//
// Created by blues on 2024/10/18.
//

#pragma once

#include <vector>
#include <core/math/Vector3.h>
#include <core/math/MathUtil.h>
#include <core/shapes/Shapes.h>

namespace sky {

    struct OctreeChild {
        uint8_t index;

        static constexpr uint8_t INVALID = 8;
        explicit constexpr OctreeChild(uint8_t id) : index(id) {}
        constexpr OctreeChild() : index(INVALID) {}
        constexpr OctreeChild(uint8_t x, uint8_t y, uint8_t z)
        {
            index = (x << 0) | (y << 1) | (z << 2);
        }

        Vector3 Offset(const Vector3 &ori, float ext) const
        {
            auto ix = static_cast<float>((((index >> 0) & 1) << 1) - 1);
            auto iy = static_cast<float>((((index >> 1) & 1) << 1) - 1);
            auto iz = static_cast<float>((((index >> 2) & 1) << 1) - 1);

            return ori + Vector3(ix, iy, iz) * ext;
        }

        bool IsValid() const
        {
            return index != INVALID;
        }
    };

    template <typename T>
    struct OctreeTraits {
        static const uint32_t MAX_DEPTH = 8;
    };

    template <typename T>
    struct OctreeBoundTraits {};

    template <typename T>
    class Octree {
    public:
        using NodeIndex = uint32_t;
        static constexpr NodeIndex INVALID_IDX = ~(0U);

        using TreeTraits = OctreeTraits<T>;
        using BoundType = typename TreeTraits::BoundType;
        using BoundTraits = OctreeBoundTraits<BoundType>;

        static constexpr uint32_t MAX_DEPTH        = TreeTraits ::MAX_DEPTH;
        static constexpr uint32_t MAX_ELEMENT_LEAF = TreeTraits ::MAX_ELEMENT_LEAF;

        struct ElementIndex {
            NodeIndex nodeIndex = INVALID_IDX;
            uint32_t eleIndex   = INVALID_IDX;
        };

        struct TreeNode {
            Vector3 origin = VEC3_ZERO;
            float ext = 0.f;

            NodeIndex idxChild = INVALID_IDX;
            uint32_t numElements  = 0;
            bool IsLeaf() const { return idxChild == INVALID_IDX; }
        };

        void AddElement(const T &element)
        {
            const auto &bounds = TreeTraits::GetBounds(element);
            Insert(0, element, bounds);
        }

        void UpdateElement(ElementIndex id, const T &newElement)
        {
            if (id.nodeIndex >= nodes.size() || id.eleIndex >= elements[id.nodeIndex].size()) {
                return;
            }

            const auto &newBounds = TreeTraits::GetBounds(newElement);
            const auto &oldBounds = TreeTraits::GetBounds(elements[id.nodeIndex][id.eleIndex]);

            const bool staysInNode = id.nodeIndex == 0 || FitsInNode(nodes[id.nodeIndex], newBounds);
            if (staysInNode &&
                (nodes[id.nodeIndex].IsLeaf() || GetChild(nodes[id.nodeIndex], newBounds).index == GetChild(nodes[id.nodeIndex], oldBounds).index)) {
                elements[id.nodeIndex][id.eleIndex] = newElement;
            } else {
                // Otherwise, remove and re-add
                RemoveElement(id);
                AddElement(newElement);
            }
        }

        void RemoveElement(ElementIndex id)
        {
            // Safety check: validate node index and element index validity
            if (id.nodeIndex >= nodes.size() || id.eleIndex >= elements[id.nodeIndex].size()) {
                return;
            }

            auto &elementList = elements[id.nodeIndex];

            if (id.eleIndex < elementList.size()) {
                elementList[id.eleIndex] = elementList.back();
                TreeTraits::IndexChanged(elementList[id.eleIndex], id);
            }
            elementList.pop_back();

            // Recursively update parent node count
            NodeIndex tmpIdx = id.nodeIndex;
            while (true) {
                nodes[tmpIdx].numElements--;
                if (tmpIdx == 0) {
                    break;
                }
                tmpIdx = parentLinks[(tmpIdx - 1) / 8];
            }
        }

        template <typename Func>
        void ForeachWithBoundTestWith(NodeIndex index, const BoundType &bounds, const Func &func)
        {
            if (nodes[index].numElements > 0) {

                for (auto &element : elements[index]) {
                    if (BoundTraits::Intersect(TreeTraits::GetBounds(element), bounds)) {
                        func(element);
                    }
                }

                if (!nodes[index].IsLeaf()) {
                    const auto queryCenter = BoundTraits::GetCenter(bounds);
                    const auto queryExtent = BoundTraits::GetExtent(bounds);
                    const auto childStart  = nodes[index].idxChild;
                    for (uint8_t i = 0; i < 8; ++i) {
                        const auto &child       = nodes[childStart + i];
                        const float childHalf   = child.ext * 0.5f;
                        if (child.numElements > 0 &&
                            std::abs(queryCenter.x - child.origin.x) <= queryExtent.x + childHalf &&
                            std::abs(queryCenter.y - child.origin.y) <= queryExtent.y + childHalf &&
                            std::abs(queryCenter.z - child.origin.z) <= queryExtent.z + childHalf) {
                            ForeachWithBoundTestWith(childStart + i, bounds, func);
                        }
                    }
                }
            }
        }

        template <typename Func>
        void ForeachWithBoundTest(const BoundType &bounds, const Func &func)
        {
            ForeachWithBoundTestWith(0, bounds, func);
        }

        // Get tree statistics
        uint32_t GetNodeCount() const
        {
            return static_cast<uint32_t>(nodes.size());
        }

        uint32_t GetElementCount() const
        {
            uint32_t count = 0;
            for (const auto &elementList : elements) {
                count += static_cast<uint32_t>(elementList.size());
            }
            return count;
        }

        // Clear tree but keep the root node
        void Clear()
        {
            if (!nodes.empty()) {
                nodes.resize(1);
                elements.resize(1);
                elements[0].clear();
                nodes[0].idxChild = INVALID_IDX;
                nodes[0].numElements = 0;
                parentLinks.clear();
                parentLinks.emplace_back(INVALID_IDX);
                freeList.clear();
            }
        }

        explicit Octree(float maxExtent, const Vector3 &ori = VEC3_ZERO)
            : leafExtent(maxExtent * std::pow(0.5f, static_cast<float>(MAX_DEPTH)))
        {
            nodes.emplace_back(TreeNode{ori, maxExtent});
            elements.emplace_back();
        }

        ~Octree() = default;
    private:
        NodeIndex AllocateNodes()
        {
            NodeIndex index;
            if (!freeList.empty()) {
                index = freeList.back();
                freeList.pop_back();
            } else {
                index = static_cast<NodeIndex>(nodes.size());
                nodes.resize(nodes.size() + 8);
                elements.resize(elements.size() + 8);
                parentLinks.emplace_back();
            }
            return index;
        }

        bool FitsInNode(const TreeNode &node, const BoundType &bounds) const
        {
            const auto  center = BoundTraits::GetCenter(bounds);
            const auto  extent = BoundTraits::GetExtent(bounds);
            const float half   = node.ext * 0.5f;
            return std::abs(center.x - node.origin.x) + extent.x <= half &&
                   std::abs(center.y - node.origin.y) + extent.y <= half &&
                   std::abs(center.z - node.origin.z) + extent.z <= half;
        }

        OctreeChild GetChild(const TreeNode &node, const BoundType &queryBounds)
        {
            const auto queryCenter = BoundTraits::GetCenter(queryBounds);
            const auto queryExtent = BoundTraits::GetExtent(queryBounds);
            const auto childExt = node.ext / 4.f;

            // Calculate distance difference between query bounds and child node centers
            const auto diffToCenter = queryCenter - node.origin;
            const auto negativeChildCenter = node.origin - Vector3(childExt);
            const auto positiveChildCenter = node.origin + Vector3(childExt);

            const auto distToNegative = Vector3(std::abs(queryCenter.x - negativeChildCenter.x),
                                                std::abs(queryCenter.y - negativeChildCenter.y),
                                                std::abs(queryCenter.z - negativeChildCenter.z));
            const auto distToPositive = Vector3(std::abs(positiveChildCenter.x - queryCenter.x),
                                                std::abs(positiveChildCenter.y - queryCenter.y),
                                                std::abs(positiveChildCenter.z - queryCenter.z));
            const auto minDist   = Min(distToNegative, distToPositive);
            const auto minExtent = queryExtent + minDist;

            // Check if exceeds single child node range
            if (minExtent.x > childExt || minExtent.y > childExt || minExtent.z > childExt) {
                return {};
            }

            // Determine child node position (0 or 1)
            uint8_t x = diffToCenter.x > 0.f ? 1 : 0;
            uint8_t y = diffToCenter.y > 0.f ? 1 : 0;
            uint8_t z = diffToCenter.z > 0.f ? 1 : 0;
            return {x, y, z};
        }

        void Insert(NodeIndex current, const T& element, const BoundType &bounds)
        {
            nodes[current].numElements++;

            if (nodes[current].IsLeaf()) {
                // check leaf element num and extent
                if (elements[current].size() >= MAX_ELEMENT_LEAF && nodes[current].ext > leafExtent) {
                    std::vector<T> tmpElements = std::move(elements[current]);

                    auto childStart = AllocateNodes();
                    for (uint32_t i = 0; i < 8; ++i) {
                        nodes[childStart + i].origin = OctreeChild(i).Offset(nodes[current].origin, nodes[current].ext / 4.f);
                        nodes[childStart + i].ext = nodes[current].ext / 2.f;
                    }

                    parentLinks[(childStart - 1) / 8] = current;
                    nodes[current].idxChild    = childStart;
                    nodes[current].numElements = 0;

                    for (auto &tmp : tmpElements) {
                        const auto &tmpBounds = TreeTraits ::GetBounds(tmp);
                        Insert(current, tmp, tmpBounds);
                    }

                    Insert(current, element, bounds);
                } else {
                    ElementIndex index = {
                        current,
                        static_cast<uint32_t>(elements[current].size())
                    };
                    elements[current].emplace_back(element);
                    TreeTraits::IndexChanged(element, index);
                }
            } else {
                auto child = GetChild(nodes[current], bounds);
                if (child.IsValid()) {
                    auto nodeIndex = nodes[current].idxChild + child.index;
                    Insert(nodeIndex, element, bounds);
                } else {
                    ElementIndex index = {
                        current,
                        static_cast<uint32_t>(elements[current].size())
                    };
                    elements[current].emplace_back(element);
                    TreeTraits::IndexChanged(element, index);
                }
            }
        }

        float leafExtent;

        std::vector<TreeNode>       nodes;
        std::vector<NodeIndex>      parentLinks;
        std::vector<std::vector<T>> elements;
        std::vector<NodeIndex>      freeList;
    };

    template <>
    struct OctreeBoundTraits<AABB> {
        static Vector3 GetCenter(const AABB &bound)
        {
            return (bound.max + bound.min) / 2.f;
        }

        static Vector3 GetExtent(const AABB &bound)
        {
            return (bound.max - bound.min) / 2.f;
        }

        static bool Intersect(const AABB &lhs, const AABB &rhs)
        {
            return Intersection(lhs, rhs);
        }
    };

} // namespace sky

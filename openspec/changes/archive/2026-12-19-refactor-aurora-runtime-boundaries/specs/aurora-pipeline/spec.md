## ADDED Requirements

### Requirement: 场景 pass 注册归属 Pipeline 公共接口

Aurora Pipeline SHALL 拥有 `RegisterScenePass` 的公共声明和实现，消费通用 FramePacket/RenderFeature 接口及既有 shader source/product context。注册默认值、场景质量、feature 唯一性检查和错误返回 SHALL 保持既有行为；Framework adaptor 的通用 RendererHost SHALL 不承载该 API。

#### Scenario: 场景生产链通过 Pipeline 注册
- **WHEN** 宿主构建场景帧并注册场景 pass
- **THEN** 显式使用 Pipeline 场景接口，生成与迁移前相同的场景 feature 和物理光照输入

#### Scenario: 注册错误保持显式返回
- **WHEN** feature ID 无效或场景质量不满足既有校验范围
- **THEN** Pipeline 注册入口返回既有错误且不追加注册命令；成功追加的命令继续由原 feature registry 校验唯一性

### Requirement: shader 材质布局以语义契约供资产适配消费

Pipeline SHALL 通过公共场景材质契约提供材质资源集合及骨骼 palette reflection 校验。该契约 SHALL 在 Pipeline 实现内复用私有 shader 布局定义，不公开或复制 MaterialBlock/SkinningBatch 的结构。Framework 资产适配 SHALL 只消费该契约，保持既有绑定、descriptor/buffer 类型、元素 stride、访问及数组条件和静态/骨骼材质接受范围。

#### Scenario: 静态材质不携带骨骼 palette
- **WHEN** SceneAssetSource 校验静态材质 reflection
- **THEN** 使用 Pipeline 契约判断 palette 是否存在，保留原静态材质接受或拒绝行为

#### Scenario: 骨骼材质遵循既有 palette 布局
- **WHEN** SceneAssetSource 校验骨骼材质 reflection
- **THEN** Pipeline 契约检查既有 set/binding、descriptor/buffer 类型、元素 stride、只读访问及单资源非数组条件，不接受不匹配布局

#### Scenario: 结构整理不改变物理光照
- **WHEN** 用迁移后的场景注册和资产适配构建相同物理场景
- **THEN** shader、光照参数、HDR/曝光/色彩转换和 GPU 绑定布局保持不变，既有物理光照与生产场景测试继续成立

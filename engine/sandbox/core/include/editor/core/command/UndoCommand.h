//
// Created on 2026/09/21.
//

#pragma once

#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace sky::editor {

    enum class CommandExecutionMode { IMMEDIATE, HOST_SAFE_TICK, END };

    // A single undoable operation. Do() applies the change, Undo() reverts it.
    // Commands carry no UI-toolkit or render dependency.
    class UndoCommand {
    public:
        explicit UndoCommand(std::string name = {}) : name(std::move(name))
        {
        }
        virtual ~UndoCommand() = default;

        virtual void Do()   = 0;
        virtual void Undo() = 0;

        // Fallible commands override these; failure must leave the edited state unchanged.
        virtual bool TryDo()
        {
            Do();
            return true;
        }
        virtual bool TryUndo()
        {
            Undo();
            return true;
        }

        virtual CommandExecutionMode GetExecutionMode() const
        {
            return CommandExecutionMode::IMMEDIATE;
        }

        // Opt-in commands check TryCommitExecution once after validation and immediately before accepting state.
        virtual bool SupportsCommitCheck() const
        {
            return false;
        }

        // The returned closure owns its notification state; history observers may destroy this command before dispatch.
        virtual std::function<void()> TakeCommittedNotification()
        {
            return {};
        }

        const std::string &GetName() const
        {
            return name;
        }

    protected:
        bool TryCommitExecution()
        {
            if (!commitCheckInstalled)
                return true;
            auto check = std::exchange(beforeCommit, {});
            return check && check();
        }

    private:
        friend class CommandService;
        std::string           name;
        std::function<bool()> beforeCommit;
        bool                  commitCheckInstalled = false;
    };

    using UndoCommandPtr = std::unique_ptr<UndoCommand>;

} // namespace sky::editor

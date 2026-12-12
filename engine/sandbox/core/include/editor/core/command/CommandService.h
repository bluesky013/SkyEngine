//
// Created on 2026/09/21.
//

#pragma once

#include <cstdint>
#include <editor/core/command/UndoCommand.h>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky::editor {

    enum class CommandSubmission { REJECTED, EXECUTED, QUEUED };
    enum class CommandCompletion { SUCCEEDED, FAILED, CANCELLED };

    // Toolkit-independent undo/redo service.
    //
    // Commands are executed immediately when passed to Execute(). A transaction
    // groups several commands into a single user-visible undo step. Observers can
    // subscribe to stack changes so views can update enabled state.
    class CommandService {
    public:
        using ChangeCallback        = std::function<void()>;
        using BeforeHistoryCallback = std::function<void()>;
        using CallbackId            = uint32_t;
        using HistoryDispatcher     = std::function<bool(bool redo)>;
        using CompletionCallback    = std::function<void(CommandCompletion)>;
        using ExecutionDispatcher   = std::function<bool(UndoCommandPtr, CompletionCallback)>;
        using BeforeCommitCallback  = std::function<bool()>;

        CommandService()  = default;
        ~CommandService() = default;

        CommandService(const CommandService &)            = delete;
        CommandService &operator=(const CommandService &) = delete;

        // A supplied check is scoped to this execution; unsupported commands and transaction groups are rejected.
        bool              Execute(UndoCommandPtr command, BeforeCommitCallback beforeCommit = {});
        CommandSubmission RequestExecute(UndoCommandPtr command, CompletionCallback completion = {});
        // Accepted deferred work must complete exactly once, including cancellation during teardown.
        void SetExecutionDispatcher(ExecutionDispatcher dispatcher);
        // One host-owned data notification, after successful history publication and command notifications.
        void SetCommittedCallback(ChangeCallback callback);

        bool Undo(BeforeCommitCallback beforeCommit = {});
        bool Redo(BeforeCommitCallback beforeCommit = {});

        // Requests may be queued by the host; synchronous traversal retains its execution contract.
        bool RequestUndo();
        bool RequestRedo();
        void SetHistoryDispatcher(HistoryDispatcher dispatcher);

        void BeginTransaction(std::string name = {});
        void EndTransaction();

        void Clear();
        void SetHistoryLimit(uint32_t limit);

        bool CanUndo() const
        {
            return !undoStack.empty();
        }
        bool CanRedo() const
        {
            return !redoStack.empty();
        }
        uint32_t GetUndoCount() const
        {
            return static_cast<uint32_t>(undoStack.size());
        }
        uint32_t GetRedoCount() const
        {
            return static_cast<uint32_t>(redoStack.size());
        }
        // Changes even for edits inside an open transaction. Hosts can detect
        // synchronous callback edits without relying on stack counts.
        uint64_t GetRevision() const
        {
            return revision;
        }

        CallbackId AddChangeCallback(ChangeCallback callback);
        void       RemoveChangeCallback(CallbackId id);

        // Runs before either history traversal, including an empty stack. Views
        // can cancel uncommitted interactions here without introducing a UI
        // dependency into the service. Callbacks run in registration order;
        // removed callbacks are skipped and recursive Undo/Redo returns false.
        CallbackId AddBeforeHistoryCallback(BeforeHistoryCallback callback);
        void       RemoveBeforeHistoryCallback(CallbackId id);

    private:
        static bool Invoke(UndoCommand &command, bool undo, BeforeCommitCallback &beforeCommit);
        void        PushExecuted(UndoCommandPtr command);
        void        Notify();
        void        PrepareHistory();
        void        TrimHistory();
        void        PublishCommitted(uint64_t generation, std::function<void()> notification);

        uint32_t                    historyLimit = 0;
        std::vector<UndoCommandPtr> undoStack;
        std::vector<UndoCommandPtr> redoStack;

        uint32_t                    transactionDepth = 0;
        std::string                 transactionName;
        std::vector<UndoCommandPtr> pending;

        std::unordered_map<CallbackId, ChangeCallback>        callbacks;
        std::unordered_map<CallbackId, BeforeHistoryCallback> beforeHistoryCallbacks;
        CallbackId                                            nextCallbackId = 1;
        HistoryDispatcher                                     historyDispatcher;
        ExecutionDispatcher                                   executionDispatcher;
        ChangeCallback                                        committedCallback;
        bool                                                  traversingHistory = false;
        uint64_t                                              historyGeneration = 0;
        uint64_t                                              revision          = 0;
    };

} // namespace sky::editor

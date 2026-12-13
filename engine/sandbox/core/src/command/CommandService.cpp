//
// Created on 2026/09/21.
//

#include <editor/core/command/CommandService.h>

#include <algorithm>
#include <utility>

namespace sky::editor {

    CommandSubmission CommandService::RequestExecute(UndoCommandPtr command, CompletionCallback completion)
    {
        if (!command) {
            if (completion)
                completion(CommandCompletion::FAILED);
            return CommandSubmission::REJECTED;
        }
        switch (command->GetExecutionMode()) {
        case CommandExecutionMode::IMMEDIATE: {
            const bool executed = Execute(std::move(command));
            if (completion)
                completion(executed ? CommandCompletion::SUCCEEDED : CommandCompletion::FAILED);
            return executed ? CommandSubmission::EXECUTED : CommandSubmission::REJECTED;
        }
        case CommandExecutionMode::HOST_SAFE_TICK: {
            const auto dispatcher = executionDispatcher;
            if (transactionDepth == 0 && dispatcher && dispatcher(std::move(command), completion))
                return CommandSubmission::QUEUED;
            break;
        }
        default: break;
        }
        if (completion)
            completion(CommandCompletion::FAILED);
        return CommandSubmission::REJECTED;
    }

    void CommandService::SetExecutionDispatcher(ExecutionDispatcher dispatcher)
    {
        executionDispatcher = std::move(dispatcher);
    }
    void CommandService::SetCommittedCallback(ChangeCallback callback)
    {
        committedCallback = std::move(callback);
    }
    void CommandService::PublishCommitted(uint64_t generation, std::function<void()> notification)
    {
        if (generation != historyGeneration)
            return;
        const auto committed = committedCallback;
        if (notification)
            notification();
        if (generation == historyGeneration && committed)
            committed();
    }

    bool CommandService::RequestUndo()
    {
        return historyDispatcher ? historyDispatcher(false) : Undo();
    }
    bool CommandService::RequestRedo()
    {
        return historyDispatcher ? historyDispatcher(true) : Redo();
    }
    void CommandService::SetHistoryDispatcher(HistoryDispatcher dispatcher)
    {
        historyDispatcher = std::move(dispatcher);
    }

    namespace {

        class HistoryTraversalScope {
        public:
            explicit HistoryTraversalScope(bool &active) : active(active)
            {
                active = true;
            }
            ~HistoryTraversalScope()
            {
                active = false;
            }

        private:
            bool &active;
        };

        // Groups an already-executed batch of commands into one undo step.
        class TransactionCommand : public UndoCommand {
        public:
            TransactionCommand(std::string name, std::vector<UndoCommandPtr> commands) : UndoCommand(std::move(name)), commands(std::move(commands))
            {
            }

            void Do() override
            {
                TryDo();
            }

            void Undo() override
            {
                TryUndo();
            }

            bool TryDo() override
            {
                size_t done = 0;
                for (; done < commands.size(); ++done) {
                    if (!commands[done]->TryDo()) {
                        while (done > 0) {
                            if (!commands[--done]->TryUndo()) {
                                return false;
                            }
                        }
                        return false;
                    }
                }
                return true;
            }

            bool TryUndo() override
            {
                for (size_t index = commands.size(); index > 0; --index) {
                    if (!commands[index - 1]->TryUndo()) {
                        for (size_t restore = index; restore < commands.size(); ++restore) {
                            if (!commands[restore]->TryDo()) {
                                return false;
                            }
                        }
                        return false;
                    }
                }
                return true;
            }

            std::function<void()> TakeCommittedNotification() override
            {
                std::vector<std::function<void()>> notifications;
                for (const auto &command : commands) {
                    if (auto notify = command->TakeCommittedNotification())
                        notifications.push_back(std::move(notify));
                }
                if (notifications.empty())
                    return {};
                return [notifications = std::move(notifications)]() {
                    for (const auto &notify : notifications)
                        notify();
                };
            }

        private:
            std::vector<UndoCommandPtr> commands;
        };

    } // namespace

    bool CommandService::Invoke(UndoCommand &command, bool undo, BeforeCommitCallback &beforeCommit)
    {
        command.commitCheckInstalled = static_cast<bool>(beforeCommit);
        command.beforeCommit         = std::move(beforeCommit);
        // A moved-from function may retain its target; release the caller frame before history notifications.
        beforeCommit      = {};
        const bool result = undo ? command.TryUndo() : command.TryDo();
        // History notifications can destroy the command, so no execution state may survive this call.
        command.commitCheckInstalled = false;
        command.beforeCommit         = {};
        return result;
    }

    bool CommandService::Execute(UndoCommandPtr command, BeforeCommitCallback beforeCommit)
    {
        if (!command || (beforeCommit && (transactionDepth != 0 || !command->SupportsCommitCheck()))) {
            return false;
        }

        const uint64_t generation = historyGeneration;
        ++revision;
        if (!Invoke(*command, false, beforeCommit)) {
            return false;
        }
        if (generation != historyGeneration) {
            return true; // A synchronous callback closed/replaced this history session.
        }
        if (transactionDepth > 0) {
            pending.push_back(std::move(command));
        } else {
            auto notify = command->TakeCommittedNotification();
            PushExecuted(std::move(command));
            PublishCommitted(generation, std::move(notify));
        }
        return true;
    }

    bool CommandService::Undo(BeforeCommitCallback beforeCommit)
    {
        if (traversingHistory || (beforeCommit && transactionDepth != 0)) {
            return false;
        }
        HistoryTraversalScope traversal(traversingHistory);
        PrepareHistory();
        if (undoStack.empty() || (beforeCommit && (transactionDepth != 0 || !undoStack.back()->SupportsCommitCheck()))) {
            return false;
        }

        const uint64_t generation = historyGeneration;
        auto           command    = std::move(undoStack.back());
        undoStack.pop_back();
        ++revision;
        if (!Invoke(*command, true, beforeCommit)) {
            if (generation == historyGeneration) {
                undoStack.push_back(std::move(command));
            }
            return false;
        }
        if (generation != historyGeneration) {
            return true;
        }
        auto notify = command->TakeCommittedNotification();
        redoStack.push_back(std::move(command));
        Notify();
        PublishCommitted(generation, std::move(notify));
        return true;
    }

    bool CommandService::Redo(BeforeCommitCallback beforeCommit)
    {
        if (traversingHistory || (beforeCommit && transactionDepth != 0)) {
            return false;
        }
        HistoryTraversalScope traversal(traversingHistory);
        PrepareHistory();
        if (redoStack.empty() || (beforeCommit && (transactionDepth != 0 || !redoStack.back()->SupportsCommitCheck()))) {
            return false;
        }

        const uint64_t generation = historyGeneration;
        auto           command    = std::move(redoStack.back());
        redoStack.pop_back();
        ++revision;
        if (!Invoke(*command, false, beforeCommit)) {
            if (generation == historyGeneration) {
                redoStack.push_back(std::move(command));
            }
            return false;
        }
        if (generation != historyGeneration) {
            return true;
        }
        auto notify = command->TakeCommittedNotification();
        undoStack.push_back(std::move(command));
        Notify();
        PublishCommitted(generation, std::move(notify));
        return true;
    }

    void CommandService::BeginTransaction(std::string name)
    {
        ++revision;
        if (transactionDepth == 0) {
            transactionName = std::move(name);
            pending.clear();
        }
        ++transactionDepth;
    }

    void CommandService::EndTransaction()
    {
        if (transactionDepth == 0) {
            return;
        }

        ++revision;
        --transactionDepth;
        if (transactionDepth > 0) {
            return;
        }

        if (pending.empty()) {
            return;
        }

        auto transaction = std::make_unique<TransactionCommand>(std::move(transactionName), std::move(pending));
        pending.clear();
        const auto generation = historyGeneration;
        auto       notify     = transaction->TakeCommittedNotification();
        PushExecuted(std::move(transaction));
        PublishCommitted(generation, std::move(notify));
    }

    void CommandService::Clear()
    {
        ++historyGeneration;
        ++revision;
        undoStack.clear();
        redoStack.clear();
        pending.clear();
        transactionDepth = 0;
        transactionName.clear();
        Notify();
    }

    CommandService::CallbackId CommandService::AddChangeCallback(ChangeCallback callback)
    {
        const CallbackId id = nextCallbackId++;
        callbacks.emplace(id, std::move(callback));
        return id;
    }

    void CommandService::RemoveChangeCallback(CallbackId id)
    {
        callbacks.erase(id);
    }

    CommandService::CallbackId CommandService::AddBeforeHistoryCallback(BeforeHistoryCallback callback)
    {
        const CallbackId id = nextCallbackId++;
        beforeHistoryCallbacks.emplace(id, std::move(callback));
        return id;
    }

    void CommandService::RemoveBeforeHistoryCallback(CallbackId id)
    {
        beforeHistoryCallbacks.erase(id);
    }

    void CommandService::PrepareHistory()
    {
        // Snapshot closures so observers can subscribe/unsubscribe or destroy a
        // form. Check membership again before dispatching a removed observer.
        std::vector<std::pair<CallbackId, BeforeHistoryCallback>> snapshot(beforeHistoryCallbacks.begin(), beforeHistoryCallbacks.end());
        std::sort(snapshot.begin(), snapshot.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        for (const auto &[id, callback] : snapshot) {
            if (beforeHistoryCallbacks.count(id) != 0 && callback) {
                callback();
            }
        }
    }

    void CommandService::TrimHistory()
    {
        if (historyLimit == 0)
            return;
        while (undoStack.size() + redoStack.size() > historyLimit) {
            if (!undoStack.empty())
                undoStack.erase(undoStack.begin());
            else
                redoStack.erase(redoStack.begin());
        }
    }

    void CommandService::SetHistoryLimit(uint32_t limit)
    {
        historyLimit     = limit;
        const auto count = undoStack.size() + redoStack.size();
        TrimHistory();
        if (count != undoStack.size() + redoStack.size()) {
            ++revision;
            Notify();
        }
    }

    void CommandService::PushExecuted(UndoCommandPtr command)
    {
        redoStack.clear();
        undoStack.push_back(std::move(command));
        TrimHistory();
        Notify();
    }

    void CommandService::Notify()
    {
        // Snapshot so callbacks may safely add or remove observers.
        const auto snapshot = callbacks;
        for (const auto &[id, callback] : snapshot) {
            if (callback) {
                callback();
            }
        }
    }

} // namespace sky::editor

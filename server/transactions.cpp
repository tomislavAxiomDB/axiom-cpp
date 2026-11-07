#include "transactions.h"

#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <sys/random.h>
#include <thread>

namespace axiom::server {
namespace {
using Digest = std::array<unsigned char, 32>;
std::string_view Namespace(std::string_view name) { return name.empty() ? "default" : name; }
uint64_t Now() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
uint64_t Add(uint64_t a, uint64_t b) {
    return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}
template<class Function> Status Guard(Function&& call) noexcept {
    try { return call(); }
    catch (const std::bad_alloc&) { return {Status::Code::kBusy}; }
    catch (const std::system_error& error) {
        try { return Status::FromError(error.code()); }
        catch (...) { return {Status::Code::kIOError}; }
    }
    catch (...) { return {Status::Code::kIncomplete}; }
}
std::string RandomId() {
    std::array<unsigned char, 16> bytes{};
    for (size_t at = 0; at < bytes.size();) {
        const auto n = ::getrandom(bytes.data() + at, bytes.size() - at, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::system_error(errno ? errno : EIO, std::system_category(), "transaction identity");
        at += static_cast<size_t>(n);
    }
    static constexpr char hex[] = "0123456789abcdef";
    std::string result; result.reserve(bytes.size() * 2);
    for (const auto byte : bytes) { result.push_back(hex[byte >> 4]); result.push_back(hex[byte & 15]); }
    return result;
}
bool ValidId(std::string_view id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}
void Number(std::string& out, uint64_t value) {
    for (unsigned shift = 0; shift != 64; shift += 8) out.push_back(static_cast<char>(value >> shift));
}
void Bytes(std::string& out, std::string_view value) { Number(out, value.size()); out.append(value); }
Digest Fingerprint(TransactionMutation kind, Slice key, Slice value) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx) throw std::bad_alloc();
    std::string header("axiom.transaction.stage.v1");
    Number(header, static_cast<unsigned>(kind)); Number(header, key.size()); Number(header, value.size());
    Digest result{}; unsigned length = 0;
    if (EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1 ||
        EVP_DigestUpdate(ctx.get(), header.data(), header.size()) != 1 ||
        (key.size() && EVP_DigestUpdate(ctx.get(), key.data(), key.size()) != 1) ||
        (value.size() && EVP_DigestUpdate(ctx.get(), value.data(), value.size()) != 1) ||
        EVP_DigestFinal_ex(ctx.get(), result.data(), &length) != 1 || length != result.size())
        throw std::runtime_error("transaction fingerprint failed");
    return result;
}
}

struct TransactionManager::Impl {
    struct Entry {
        std::string id, principal, session, name;
        std::mutex mutex;
        std::unique_ptr<Transaction> transaction;
        std::unique_ptr<ColumnFamilyHandle> family;
        WriteOptions writes;
        uint64_t created = 0;
        std::atomic<uint64_t> last{0};
        std::atomic<bool> retired{false};
        size_t bytes = 0;
        uint64_t operations = 0, last_operation = 0;
        Digest fingerprint{};
        Status result;
    };
    DB& db;
    SessionStore& sessions;
    const TransactionConfig config;
    Clock clock;
    std::atomic<bool> stopping{false};
    mutable std::mutex mutex;
    // Serialize cleanup owners, never foreground transaction calls. Stop must
    // distinguish an active client from an expiry sweep holding an idle entry.
    std::mutex maintenance_mutex;
    std::map<std::string, std::shared_ptr<Entry>, std::less<>> entries;
    std::condition_variable changed;
    uint64_t wake = 0;
    std::thread reaper;

    Impl(DB& database, SessionStore& store, TransactionConfig limits, Clock time)
        : db(database), sessions(store), config(limits), clock(std::move(time)) {}
    uint64_t Deadline(const Entry& entry) const {
        return std::min(Add(entry.created, config.max_lifetime_ms),
                        Add(entry.last.load(std::memory_order_relaxed), config.max_idle_ms));
    }
    bool Expired(const Entry& entry, uint64_t now) const { return now >= Deadline(entry); }
    void Notify() {
        { std::lock_guard<std::mutex> lock(mutex); ++wake; }
        changed.notify_all();
    }
    void Erase(const std::shared_ptr<Entry>& entry) {
        std::lock_guard<std::mutex> lock(mutex);
        const auto found = entries.find(entry->id);
        if (found != entries.end() && found->second == entry) entries.erase(found);
        ++wake; changed.notify_all();
    }
    // Caller owns entry->mutex. The native destructor never holds map mutex.
    void Retire(const std::shared_ptr<Entry>& entry) {
        entry->retired.store(true, std::memory_order_release);
        entry->transaction.reset();
        Erase(entry);
    }
    void End(const std::shared_ptr<Entry>& entry) noexcept {
        try {
            const auto now = clock();
            if (!entry->transaction || stopping.load(std::memory_order_acquire) ||
                entry->retired.load(std::memory_order_acquire) || Expired(*entry, now))
                Retire(entry);
            else entry->last.store(now, std::memory_order_relaxed);
        } catch (...) {
            entry->retired.store(true, std::memory_order_release);
            entry->transaction.reset();
        }
    }
    struct Finish {
        std::shared_ptr<Impl> owner;
        std::shared_ptr<Entry> entry;
        ~Finish() { owner->End(entry); }
    };
    Status Acquire(std::string_view principal, std::string_view session, std::string_view id,
                   std::string_view name, bool validate_session, std::shared_ptr<Entry>* output,
                   std::unique_lock<std::mutex>* ownership) {
        if (stopping.load(std::memory_order_acquire)) return Status::ShutdownInProgress("transaction manager is stopping");
        if (!ValidId(id)) return Status::InvalidArgument("invalid transaction identity");
        if (validate_session) {
            SessionInfo info;
            const auto status = sessions.Validate(principal, session, &info);
            if (!status.ok()) return status;
        }
        std::shared_ptr<Entry> entry;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto found = entries.find(id);
            if (found == entries.end()) return Status::Aborted("transaction is unknown or has ended");
            entry = found->second;
        }
        if (entry->principal != principal || entry->session != session || entry->name != Namespace(name))
            return Status::InvalidArgument("transaction owner or namespace mismatch");
        std::unique_lock<std::mutex> lock(entry->mutex, std::try_to_lock);
        if (!lock.owns_lock()) return Status::Busy("transaction already has an active caller");
        if (stopping.load(std::memory_order_acquire)) { Retire(entry); return Status::ShutdownInProgress("transaction manager is stopping"); }
        if (entry->retired.load(std::memory_order_acquire) || Expired(*entry, clock())) {
            Retire(entry); return Status::TimedOut("transaction expired");
        }
        if (!entry->transaction) return Status::Busy("transaction is starting");
        *output = std::move(entry); *ownership = std::move(lock); return {};
    }
    Status Charge(Entry& entry, size_t bytes) const {
        if (entry.operations >= config.max_operations || bytes > config.max_bytes - entry.bytes)
            return Status::Busy("transaction operation or byte limit reached");
        ++entry.operations; entry.bytes += bytes; return {};
    }
    void Sweep(bool validate_sessions = false) {
        std::vector<std::shared_ptr<Entry>> current;
        {
            std::lock_guard<std::mutex> lock(mutex);
            current.reserve(entries.size());
            for (const auto& [id, entry] : entries) { (void)id; current.push_back(entry); }
        }
        const auto now = clock();
        for (const auto& entry : current) {
            bool invalid_session = false;
            const bool candidate = stopping.load(std::memory_order_acquire) ||
                entry->retired.load(std::memory_order_acquire) || Expired(*entry, now);
            if (!candidate && validate_sessions) {
                SessionInfo info;
                const auto status = sessions.Validate(entry->principal, entry->session, &info);
                invalid_session = !status.ok() && !status.IsBusy();
            }
            if (!candidate && !invalid_session) continue;
            // Session validation may perform native I/O. Stop must be able to
            // cancel/drain that call, so serialize only the retirement section.
            std::lock_guard<std::mutex> maintenance(maintenance_mutex);
            std::unique_lock<std::mutex> lock(entry->mutex, std::try_to_lock);
            if (lock.owns_lock()) {
                // A foreground call may have refreshed last after the first
                // observation. Its mutex publishes that refresh before expiry.
                if (invalid_session || stopping.load(std::memory_order_acquire) ||
                    entry->retired.load(std::memory_order_acquire) || Expired(*entry, clock())) Retire(entry);
            } else if (invalid_session || now >= Add(entry->created, config.max_lifetime_ms)) {
                entry->retired.store(true, std::memory_order_release);
            }
        }
    }
    void Run() noexcept {
        while (!stopping.load(std::memory_order_acquire)) {
            try { Sweep(); } catch (...) {}
            std::unique_lock<std::mutex> lock(mutex);
            if (stopping.load(std::memory_order_acquire)) break;
            const auto generation = wake;
            auto delay = std::min(config.max_idle_ms, config.max_lifetime_ms);
            try {
                const auto now = clock();
                for (const auto& [id, entry] : entries) {
                    (void)id; const auto deadline = Deadline(*entry);
                    // An expired operation still in native code retires at its
                    // return boundary; do not spin while that call is active.
                    if (deadline > now) delay = std::min(delay, deadline - now);
                }
            } catch (...) {}
            const auto ready = [&] { return stopping.load(std::memory_order_acquire) || wake != generation; };
            if (entries.empty()) changed.wait(lock, ready);
            else changed.wait_for(lock, std::chrono::milliseconds(delay), ready);
        }
    }
    void Stop() noexcept {
        stopping.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> maintenance(maintenance_mutex);
        std::map<std::string, std::shared_ptr<Entry>, std::less<>> removed;
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (const auto& [id, entry] : entries) { (void)id; entry->retired.store(true, std::memory_order_release); }
            entries.swap(removed); ++wake;
        }
        changed.notify_all();
        for (const auto& [id, entry] : removed) {
            (void)id;
            std::unique_lock<std::mutex> lock(entry->mutex, std::try_to_lock);
            if (lock.owns_lock()) entry->transaction.reset();
        }
    }
};

TransactionManager::TransactionManager(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
TransactionManager::~TransactionManager() { Stop(); if (impl_->reaper.joinable()) impl_->reaper.join(); }
Status TransactionManager::Open(DB& db, SessionStore& sessions, TransactionConfig config,
                                std::unique_ptr<TransactionManager>* output, Clock clock) {
    if (!output || !config.max_transactions || !config.max_transactions_per_principal ||
        !config.max_transactions_per_session || !config.max_bytes || !config.max_operations ||
        !config.max_idle_ms || !config.max_lifetime_ms || config.max_lock_wait_ms < 0 ||
        config.max_idle_ms > INT64_MAX || config.max_lifetime_ms > INT64_MAX ||
        config.max_transactions_per_principal > config.max_transactions ||
        config.max_transactions_per_session > config.max_transactions_per_principal ||
        config.max_idle_ms > config.max_lifetime_ms)
        return Status::InvalidArgument("transaction limits must be explicit and positive");
    return Guard([&]() -> Status {
        auto impl = std::make_shared<Impl>(db, sessions, config, clock ? std::move(clock) : Clock(Now));
        auto manager = std::unique_ptr<TransactionManager>(new TransactionManager(impl));
        impl->reaper = std::thread([state = impl.get()] { state->Run(); });
        *output = std::move(manager); return {};
    });
}
Status TransactionManager::Begin(std::string_view principal, std::string_view session,
                                 std::string_view name, const WriteOptions& writes,
                                 const TransactionOptions& options, TransactionInfo* output) {
    auto impl = impl_;
    return Guard([&]() -> Status {
        if (!output || principal.empty() || session.empty() || SessionStore::IsInternalNamespace(Namespace(name)) ||
            writes.lock_timeout_ms < 0 || writes.lock_timeout_ms > impl->config.max_lock_wait_ms ||
            options.lock_timeout_ms < 0 || options.lock_timeout_ms > impl->config.max_lock_wait_ms)
            return Status::InvalidArgument("invalid transaction identity, namespace or lock wait");
        if (impl->stopping.load(std::memory_order_acquire)) return Status::ShutdownInProgress("transaction manager is stopping");
        SessionInfo info; auto status = impl->sessions.Validate(principal, session, &info);
        if (!status.ok()) return status;
        size_t bytes = 0;
        for (const auto part : {principal, session, Namespace(name)}) {
            if (part.size() > impl->config.max_bytes - bytes) return Status::Busy("transaction identity exceeds byte limit");
            bytes += part.size();
        }
        auto entry = std::make_shared<Impl::Entry>();
        entry->id = RandomId(); entry->principal = principal; entry->session = session; entry->name = Namespace(name);
        if (entry->id.size() > impl->config.max_bytes - bytes) return Status::Busy("transaction identity exceeds byte limit");
        entry->bytes = bytes + entry->id.size(); entry->writes = writes;
        std::string result_id = entry->id; // Allocate before registering native state.
        entry->created = impl->clock(); entry->last.store(entry->created, std::memory_order_relaxed);
        status = impl->db.GetColumnFamily(entry->name, &entry->family);
        if (!status.ok()) return status;
        std::unique_lock<std::mutex> ownership(entry->mutex);
        {
            std::lock_guard<std::mutex> lock(impl->mutex);
            if (impl->stopping.load(std::memory_order_acquire)) return Status::ShutdownInProgress("transaction manager is stopping");
            size_t principal_count = 0, session_count = 0;
            for (const auto& [id, item] : impl->entries) {
                (void)id;
                if (item->principal == principal) ++principal_count;
                if (item->session == session) ++session_count;
            }
            if (impl->entries.size() >= impl->config.max_transactions ||
                principal_count >= impl->config.max_transactions_per_principal ||
                session_count >= impl->config.max_transactions_per_session)
                return Status::Busy("transaction count limit reached");
            if (!impl->entries.emplace(entry->id, entry).second) return Status::Busy("transaction identity collision");
        }
        Impl::Finish cleanup{impl, entry};
        status = impl->db.BeginTransaction(writes, options, &entry->transaction);
        if (!status.ok()) { impl->Retire(entry); return status; }
        if (impl->stopping.load(std::memory_order_acquire)) {
            impl->Retire(entry); return Status::ShutdownInProgress("transaction manager is stopping");
        }
        if (entry->retired.load(std::memory_order_acquire) || impl->Expired(*entry, impl->clock())) {
            impl->Retire(entry); return Status::TimedOut("transaction expired during begin");
        }
        output->id.swap(result_id); impl->Notify(); return {};
    });
}
Status TransactionManager::Get(std::string_view principal, std::string_view session, std::string_view id,
                               std::string_view name, Slice key, bool for_update, std::vector<uint8_t>* value) {
    auto impl = impl_;
    return Guard([&]() -> Status {
        if (!key.valid() || !value) return Status::InvalidArgument("invalid transaction read");
        value->clear();
        std::shared_ptr<Impl::Entry> entry; std::unique_lock<std::mutex> ownership;
        auto status = impl->Acquire(principal, session, id, name, true, &entry, &ownership);
        if (!status.ok()) return status;
        Impl::Finish cleanup{impl, entry};
        status = impl->Charge(*entry, key.size());
        if (status.ok()) status = for_update ? entry->transaction->GetForUpdate(*entry->family, key, value) :
                                              entry->transaction->Get(*entry->family, key, value);
        if (status.code() == Status::Code::kAborted) impl->Retire(entry);
        return status;
    });
}
Status TransactionManager::Write(std::string_view principal, std::string_view session, std::string_view id,
                                 std::string_view name, uint64_t number, TransactionMutation mutation,
                                 Slice key, Slice value, TransactionWriteResult* output) {
    if (output) *output = {};
    auto impl = impl_;
    return Guard([&]() -> Status {
        if (!output || !number || !key.valid() || !value.valid() ||
            (mutation != TransactionMutation::Put && mutation != TransactionMutation::Delete &&
             mutation != TransactionMutation::Insert && mutation != TransactionMutation::Merge) ||
            (mutation == TransactionMutation::Delete && !value.empty()))
            return Status::InvalidArgument("invalid transaction mutation");
        if (key.size() > impl->config.max_bytes || value.size() > impl->config.max_bytes - key.size())
            return Status::Busy("transaction mutation exceeds byte limit");
        std::shared_ptr<Impl::Entry> entry; std::unique_lock<std::mutex> ownership;
        auto status = impl->Acquire(principal, session, id, name, true, &entry, &ownership);
        if (!status.ok()) return status;
        Impl::Finish cleanup{impl, entry};
        const auto fingerprint = Fingerprint(mutation, key, value);
        if (number == entry->last_operation) {
            if (entry->fingerprint != fingerprint) return Status::InvalidArgument("transaction operation number reused with different bytes");
            output->replayed = true; output->recorded = true; return entry->result;
        }
        if (entry->last_operation == UINT64_MAX || number != entry->last_operation + 1)
            return Status::InvalidArgument("transaction operation number is old or has a gap");
        auto interrupted = Status::Incomplete("transaction operation interrupted");
        status = impl->Charge(*entry, key.size() + value.size());
        if (!status.ok()) return status;
        // Allocate the fallback before calling native code: an exception after
        // staging must never permit a duplicate Merge/Insert to execute again.
        entry->result = std::move(interrupted);
        entry->fingerprint = fingerprint; entry->last_operation = number;
        output->recorded = true;
        status = Guard([&]() -> Status {
            switch (mutation) {
            case TransactionMutation::Put: return entry->transaction->Put(*entry->family, key, value);
            case TransactionMutation::Delete: return entry->transaction->Delete(*entry->family, key);
            case TransactionMutation::Insert: return entry->transaction->Insert(*entry->family, key, value);
            case TransactionMutation::Merge: return entry->transaction->Merge(*entry->family, key, value);
            }
            return Status::InvalidArgument("unknown transaction mutation");
        });
        entry->result = std::move(status);
        if (entry->result.code() == Status::Code::kAborted) impl->Retire(entry);
        return entry->result;
    });
}
Status TransactionManager::Scan(std::string_view principal, std::string_view session, std::string_view id,
                                std::string_view name, const TransactionScanOptions& options,
                                const RowConsumer& consume, TransactionScanResult* output) {
    if (output) *output = {};
    auto impl = impl_;
    return Guard([&]() -> Status {
        if (!output || !consume || !options.limit || !options.max_response_bytes ||
            (options.begin && options.end && Slice(*options.begin).compare(*options.end) >= 0))
            return Status::InvalidArgument("invalid transaction scan");
        size_t input = 0;
        for (const auto& bound : {options.begin, options.end}) if (bound) {
            if (bound->size() > impl->config.max_bytes - input) return Status::Busy("transaction scan exceeds byte limit");
            input += bound->size();
        }
        std::shared_ptr<Impl::Entry> entry; std::unique_lock<std::mutex> ownership;
        auto status = impl->Acquire(principal, session, id, name, true, &entry, &ownership);
        if (!status.ok()) return status;
        Impl::Finish cleanup{impl, entry};
        status = impl->Charge(*entry, input); if (!status.ok()) return status;
        ReadOptions read;
        if (options.begin) read.iterate_lower_bound = *options.begin;
        if (options.end) read.iterate_upper_bound = *options.end;
        auto cursor = entry->transaction->NewIterator(read, *entry->family);
        if (!cursor) return Status::Busy("transaction scan iterator unavailable");
        if (options.reverse) cursor->SeekToLast(); else cursor->SeekToFirst();
        size_t bytes = 0;
        while (cursor->Valid() && output->rows < options.limit) {
            if (impl->stopping.load(std::memory_order_acquire)) return Status::ShutdownInProgress("transaction manager is stopping");
            if (entry->retired.load(std::memory_order_acquire) || impl->Expired(*entry, impl->clock()))
                return Status::TimedOut("transaction expired during scan");
            const auto key = cursor->key(), value = cursor->value();
            if (key.size() > options.max_response_bytes - bytes) return Status::Busy("transaction scan response limit reached");
            bytes += key.size();
            if (value.size() > options.max_response_bytes - bytes) return Status::Busy("transaction scan response limit reached");
            bytes += value.size();
            status = consume(key, value); if (!status.ok()) return status;
            ++output->rows;
            if (options.reverse) cursor->Prev(); else cursor->Next();
        }
        output->limit_reached = output->rows == options.limit;
        return cursor->status();
    });
}
Status TransactionManager::Commit(std::string_view principal, std::string_view session, std::string_view id,
                                  std::string_view name, uint64_t number, const WriteOptions& writes,
                                  SessionResult* output) {
    if (output) *output = {};
    auto impl = impl_;
    return Guard([&]() -> Status {
        if (!output || !ValidId(id) || Namespace(name).size() > impl->config.max_bytes ||
            SessionStore::IsInternalNamespace(Namespace(name))) return Status::InvalidArgument("invalid transaction commit");
        if (impl->stopping.load(std::memory_order_acquire)) return Status::ShutdownInProgress("transaction manager is stopping");
        std::string canonical("axiom.transaction.commit.v1");
        Bytes(canonical, id); Bytes(canonical, Namespace(name));
        canonical.push_back(writes.sync ? 1 : 0); canonical.push_back(writes.no_slowdown ? 1 : 0);
        return impl->sessions.ExecuteTransaction(principal, session, number, canonical, writes,
            [&](const ColumnFamilyHandle& receipts, Slice receipt_key, Slice receipt_value) -> Status {
                std::shared_ptr<Impl::Entry> entry; std::unique_lock<std::mutex> ownership;
                auto status = impl->Acquire(principal, session, id, name, false, &entry, &ownership);
                if (!status.ok()) return status;
                Impl::Finish cleanup{impl, entry};
                if (entry->writes.sync != writes.sync || entry->writes.no_slowdown != writes.no_slowdown)
                    return Status::InvalidArgument("commit policy differs from transaction begin");
                // Freeze before appending the receipt. All exit paths retire
                // the native program, including an exception or failed commit.
                entry->retired.store(true, std::memory_order_release);
                status = entry->transaction->Put(receipts, receipt_key, receipt_value);
                if (status.ok()) status = entry->transaction->Commit();
                return status;
            }, output);
    });
}
Status TransactionManager::Abort(std::string_view principal, std::string_view session, std::string_view id,
                                 std::string_view name) {
    auto impl = impl_;
    return Guard([&]() -> Status {
        std::shared_ptr<Impl::Entry> entry; std::unique_lock<std::mutex> ownership;
        auto status = impl->Acquire(principal, session, id, name, true, &entry, &ownership);
        if (!status.ok()) return status;
        impl->Retire(entry); return {};
    });
}
void TransactionManager::Stop() noexcept { impl_->Stop(); }
void TransactionManager::SweepExpired() noexcept { try { impl_->Sweep(true); } catch (...) {} }
size_t TransactionManager::Size() const { std::lock_guard<std::mutex> lock(impl_->mutex); return impl_->entries.size(); }
} // namespace axiom::server

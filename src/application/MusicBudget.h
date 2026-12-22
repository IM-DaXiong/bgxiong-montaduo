#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <string>

namespace montaduo::application {

struct MusicRequest {
    std::string provider;
    bool paid{false};
    int64_t budgetCents{0};
    int64_t quoteCents{0};
};

struct MusicDecision {
    bool ok{false};
    std::string code;
    std::string message;
};

// Paid music is refused until the user has set a project budget that covers the quote.
// Free or local sources are allowed without a budget. This is the in-repo gate; the host
// music_generation service is not called here.
inline MusicDecision authorizeMusic(const MusicRequest& req) {
    if (!req.paid) {
        return {true, "free_ok", "Free or local music does not require a budget"};
    }
    if (req.budgetCents <= 0) {
        return {false, "no_budget", "Paid music is blocked until the project budget is set"};
    }
    if (req.quoteCents <= 0) {
        return {false, "missing_quote_cap", "Paid music requires an explicit positive quote cap"};
    }
    if (req.quoteCents > req.budgetCents) {
        return {false, "budget_exceeded", "Quote exceeds the remaining project budget"};
    }
    return {true, "budget_ok", "Paid music is authorized within the project budget"};
}

/** T15 / C01 / H08: Atomic SQLite-backed music budget ledger supporting
    setBudget -> reserve -> settle | release | reconcile with IMMEDIATE transactions
    so concurrent over-budget requests can never exceed the project cap. */
class MusicBudgetLedger {
public:
    static void ensureSchema(sqlite3* db) {
        const char* sql =
            "CREATE TABLE IF NOT EXISTS music_budget_config("
            "  id INTEGER PRIMARY KEY CHECK(id=1),"
            "  currency TEXT NOT NULL,"
            "  limit_cents INTEGER NOT NULL"
            ");"
            "CREATE TABLE IF NOT EXISTS music_budget_reservation("
            "  reservation_id TEXT PRIMARY KEY,"
            "  provider TEXT NOT NULL,"
            "  currency TEXT NOT NULL,"
            "  quote_cents INTEGER NOT NULL,"
            "  settled_cents INTEGER NOT NULL DEFAULT 0,"
            "  state TEXT NOT NULL," // reserved | settled | released | unknown
            "  run_id TEXT,"
            "  note TEXT"
            ");";
        sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
    }

    static nlohmann::json status(sqlite3* db) {
        ensureSchema(db);
        std::string currency = "CNY";
        int64_t limit = 0;
        {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db, "SELECT currency, limit_cents FROM music_budget_config WHERE id=1", -1, &st, nullptr) == SQLITE_OK) {
                if (sqlite3_step(st) == SQLITE_ROW) {
                    const auto* c = sqlite3_column_text(st, 0);
                    if (c) currency = reinterpret_cast<const char*>(c);
                    limit = sqlite3_column_int64(st, 1);
                }
                sqlite3_finalize(st);
            }
        }
        int64_t reserved = 0, settled = 0;
        nlohmann::json items = nlohmann::json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db, "SELECT reservation_id, provider, currency, quote_cents, settled_cents, state, COALESCE(run_id,''), COALESCE(note,'') FROM music_budget_reservation", -1, &st, nullptr) == SQLITE_OK) {
            while (sqlite3_step(st) == SQLITE_ROW) {
                const std::string rid = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
                const std::string prov = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
                const std::string cur = reinterpret_cast<const char*>(sqlite3_column_text(st, 2));
                const int64_t q = sqlite3_column_int64(st, 3);
                const int64_t s = sqlite3_column_int64(st, 4);
                const std::string state = reinterpret_cast<const char*>(sqlite3_column_text(st, 5));
                const std::string runId = reinterpret_cast<const char*>(sqlite3_column_text(st, 6));
                const std::string note = reinterpret_cast<const char*>(sqlite3_column_text(st, 7));
                if (state == "reserved" || state == "unknown") reserved += q;
                if (state == "settled") settled += s;
                items.push_back({{"reservationId", rid}, {"provider", prov}, {"currency", cur},
                                 {"quoteCents", q}, {"settledCents", s}, {"state", state},
                                 {"runId", runId}, {"note", note}});
            }
            sqlite3_finalize(st);
        }
        return {
            {"ok", true},
            {"currency", currency},
            {"limitCents", limit},
            {"reservedCents", reserved},
            {"settledCents", settled},
            {"remainingCents", std::max<int64_t>(0, limit - reserved - settled)},
            {"reservations", items}
        };
    }

    static nlohmann::json setBudget(sqlite3* db, const std::string& currency, int64_t limitCents) {
        ensureSchema(db);
        if (limitCents < 0) return {{"ok", false}, {"code", "invalid_budget"}, {"message", "limitCents must be >= 0"}};
        sqlite3_stmt* st = nullptr;
        sqlite3_prepare_v2(db, "INSERT INTO music_budget_config(id,currency,limit_cents) VALUES(1,?,?) ON CONFLICT(id) DO UPDATE SET currency=excluded.currency, limit_cents=excluded.limit_cents", -1, &st, nullptr);
        sqlite3_bind_text(st, 1, currency.empty() ? "CNY" : currency.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 2, limitCents);
        sqlite3_step(st);
        sqlite3_finalize(st);
        return status(db);
    }

    static nlohmann::json reserve(sqlite3* db, const std::string& reservationId, const std::string& provider,
                                  const std::string& currency, int64_t quoteCents, const std::string& runId = {}) {
        ensureSchema(db);
        if (reservationId.empty()) return {{"ok", false}, {"code", "missing_reservation_id"}, {"message", "reservationId required"}};
        if (quoteCents <= 0) return {{"ok", false}, {"code", "missing_quote_cap"}, {"message", "positive quoteCents cap is required before reserve"}};
        if (sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
            return {{"ok", false}, {"code", "db_busy"}, {"message", "cannot acquire budget lock"}};
        }
        auto rollback = [&]() { sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); };

        // Idempotent check
        {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db, "SELECT state, quote_cents FROM music_budget_reservation WHERE reservation_id=?", -1, &st, nullptr) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, reservationId.c_str(), -1, SQLITE_TRANSIENT);
                if (sqlite3_step(st) == SQLITE_ROW) {
                    const std::string state = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
                    const int64_t q = sqlite3_column_int64(st, 1);
                    sqlite3_finalize(st);
                    rollback();
                    return {{"ok", true}, {"idempotent", true}, {"reservationId", reservationId}, {"state", state}, {"quoteCents", q}};
                }
                sqlite3_finalize(st);
            }
        }

        const auto stJson = status(db);
        const std::string projCur = stJson.value("currency", "CNY");
        const int64_t remaining = stJson.value("remainingCents", int64_t{0});
        if (!currency.empty() && currency != projCur) {
            rollback();
            return {{"ok", false}, {"code", "currency_mismatch"}, {"message", "currency does not match project budget currency " + projCur}};
        }
        if (quoteCents > remaining) {
            rollback();
            return {{"ok", false}, {"code", "budget_exceeded"},
                    {"message", "quote exceeds remaining budget"},
                    {"remainingCents", remaining}, {"quoteCents", quoteCents}};
        }

        sqlite3_stmt* ins = nullptr;
        sqlite3_prepare_v2(db, "INSERT INTO music_budget_reservation(reservation_id,provider,currency,quote_cents,settled_cents,state,run_id,note) VALUES(?,?,?,?,0,'reserved',?,'')", -1, &ins, nullptr);
        sqlite3_bind_text(ins, 1, reservationId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, provider.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 3, projCur.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(ins, 4, quoteCents);
        sqlite3_bind_text(ins, 5, runId.c_str(), -1, SQLITE_TRANSIENT);
        const int rc = sqlite3_step(ins);
        sqlite3_finalize(ins);
        if (rc != SQLITE_DONE) {
            rollback();
            return {{"ok", false}, {"code", "reserve_failed"}, {"message", "insert failed"}};
        }
        sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
        auto res = status(db);
        res["reservationId"] = reservationId;
        res["state"] = "reserved";
        return res;
    }

    static nlohmann::json transition(sqlite3* db, const std::string& reservationId,
                                     const std::string& nextState, int64_t settledCents = 0,
                                     const std::string& note = {}) {
        ensureSchema(db);
        if (sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
            return {{"ok", false}, {"code", "db_busy"}, {"message", "cannot acquire budget lock"}};
        }
        auto rollback = [&]() { sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); };
        sqlite3_stmt* q = nullptr;
        sqlite3_prepare_v2(db, "SELECT quote_cents, state FROM music_budget_reservation WHERE reservation_id=?", -1, &q, nullptr);
        sqlite3_bind_text(q, 1, reservationId.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(q) != SQLITE_ROW) {
            sqlite3_finalize(q);
            rollback();
            return {{"ok", false}, {"code", "reservation_not_found"}, {"message", "unknown reservationId"}};
        }
        const int64_t quote = sqlite3_column_int64(q, 0);
        const std::string curState = reinterpret_cast<const char*>(sqlite3_column_text(q, 1));
        sqlite3_finalize(q);

        if (nextState == "settled" && (settledCents < 0 || settledCents > quote)) {
            rollback();
            return {{"ok", false}, {"code", "settle_exceeds_quote"}, {"message", "settledCents exceeds reserved quoteCents"}};
        }
        if (curState == "released" && nextState == "settled") {
            rollback();
            return {{"ok", false}, {"code", "invalid_transition"}, {"message", "cannot settle a released reservation"}};
        }

        sqlite3_stmt* u = nullptr;
        sqlite3_prepare_v2(db, "UPDATE music_budget_reservation SET state=?, settled_cents=?, note=? WHERE reservation_id=?", -1, &u, nullptr);
        sqlite3_bind_text(u, 1, nextState.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(u, 2, nextState == "settled" ? settledCents : 0);
        sqlite3_bind_text(u, 3, note.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(u, 4, reservationId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(u);
        sqlite3_finalize(u);
        sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
        auto res = status(db);
        res["reservationId"] = reservationId;
        res["state"] = nextState;
        return res;
    }
};

}  // namespace montaduo::application

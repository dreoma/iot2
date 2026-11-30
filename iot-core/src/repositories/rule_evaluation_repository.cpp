#include "rule_evaluation_repository.h"

#include <json/reader.h>
#include <sstream>
#include <stdexcept>
#include <utility>

using namespace drogon::orm;

namespace {
const std::string fence =
    " WHERE telemetry_id=$1 AND status='processing' AND lease_token=$2::uuid"
    " AND lease_until>clock_timestamp() RETURNING telemetry_id";
const std::string finishSql = "DELETE FROM telemetry_rule_jobs" + fence;
const std::string retrySql =
    "UPDATE telemetry_rule_jobs SET status='pending', lease_until=NULL, lease_token=NULL,"
    " last_error='rules_unavailable', next_attempt_at=clock_timestamp()+"
    " make_interval(secs=>LEAST(60, power(2, LEAST(attempts-1,6))::integer))" + fence;
const std::string failSql =
    "UPDATE telemetry_rule_jobs SET status='failed', lease_until=NULL, lease_token=NULL,"
    " last_error='invalid_context'" + fence;

void markAsync(const DbClientPtr &db, const std::string &sql, long long id,
               const std::string &lease, RuleEvaluationRepository::Mark done,
               RuleEvaluationRepository::Failure error)
{
    db->execSqlAsync(sql, [done = std::move(done)](const Result &rows) {
        done(!rows.empty());
    }, std::move(error), id, lease);
}
}

RuleEvaluationRepository::RuleEvaluationRepository(DbClientPtr mainDb) : db_(std::move(mainDb))
{
    if (!db_) throw std::invalid_argument("main database is required");
}

std::optional<RuleEvaluationRepository::Job> RuleEvaluationRepository::claimReady() const
{
    const auto rows = db_->execSqlSync(R"SQL(
        WITH candidate AS (
            SELECT telemetry_id FROM telemetry_rule_jobs
            WHERE (status='pending' AND next_attempt_at<=clock_timestamp())
               OR (status='processing' AND lease_until<=clock_timestamp())
            ORDER BY next_attempt_at, telemetry_id
            FOR UPDATE SKIP LOCKED LIMIT 1
        )
        UPDATE telemetry_rule_jobs j SET status='processing',
            attempts=CASE WHEN attempts<9223372036854775807 THEN attempts+1 ELSE attempts END,
            lease_until=clock_timestamp()+interval '30 seconds', lease_token=gen_random_uuid()
        FROM candidate c WHERE j.telemetry_id=c.telemetry_id
        RETURNING j.telemetry_id,j.device_id,j.user_id,j.attempts,j.context,j.lease_token
    )SQL");
    if (rows.empty()) return std::nullopt;
    const auto &r = rows[0];
    Job job{r["telemetry_id"].as<long long>(), r["device_id"].as<long long>(),
            r["user_id"].as<long long>(), r["attempts"].as<long long>(), {},
            r["lease_token"].as<std::string>()};
    Json::CharReaderBuilder reader;
    std::string errors;
    std::istringstream input(r["context"].as<std::string>());
    // Keep an invalid snapshot claimable so the service can mark it terminal.
    if (!Json::parseFromStream(reader, input, &job.context, &errors)) job.context = Json::Value();
    return job;
}

bool RuleEvaluationRepository::finish(long long id, const std::string &lease) const
{ return !db_->execSqlSync(finishSql, id, lease).empty(); }
bool RuleEvaluationRepository::retry(long long id, const std::string &lease) const
{ return !db_->execSqlSync(retrySql, id, lease).empty(); }
bool RuleEvaluationRepository::fail(long long id, const std::string &lease) const
{ return !db_->execSqlSync(failSql, id, lease).empty(); }

void RuleEvaluationRepository::finish(long long id, const std::string &lease, Mark done, Failure error) const
{ markAsync(db_, finishSql, id, lease, std::move(done), std::move(error)); }
void RuleEvaluationRepository::retry(long long id, const std::string &lease, Mark done, Failure error) const
{ markAsync(db_, retrySql, id, lease, std::move(done), std::move(error)); }
void RuleEvaluationRepository::fail(long long id, const std::string &lease, Mark done, Failure error) const
{ markAsync(db_, failSql, id, lease, std::move(done), std::move(error)); }

/*
 * oh-settime: set the wall clock through OpenHarmony's time service (system ability 3702),
 * the way Settings, the telephony service (network time) and NTP do.  Test tool; not for
 * the image.
 *
 * The service wants ohos.permission.SET_TIME: run it as
 *     as-token telephony oh-settime 1764400000000
 *
 * usage: oh-settime EPOCH_MS      milliseconds since 1970-01-01 UTC
 */
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <sys/time.h>

#include "time_service_client.h"

static int64_t NowMs()
{
    struct timeval tv = {0, 0};
    gettimeofday(&tv, nullptr);
    return static_cast<int64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: oh-settime EPOCH_MS\n");
        return 2;
    }
    int64_t ms = strtoll(argv[1], nullptr, 10);
    int64_t before = NowMs();
    auto client = OHOS::MiscServices::TimeServiceClient::GetInstance();
    if (client == nullptr) {
        fprintf(stderr, "oh-settime: no time service client\n");
        return 1;
    }
    int32_t code = 0;
    bool ok = client->SetTime(ms, code);
    printf("TimeServiceClient::SetTime(%" PRId64 ") = %s, code %d; clock before %" PRId64 " ms, after %" PRId64 " ms\n",
        ms, ok ? "true" : "false", code, before, NowMs());
    return ok ? 0 : 1;
}

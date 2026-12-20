#include "ui/StreamView.h"
#include "vpn/ConnectionRoute.h"

#include <cstdio>

int main() {
    using Route = ConnectionRoute;
    const struct {
        const char* json;
        Route expected;
    } cases[] = {
        {R"({"chains":["proxy"]})", Route::Vpn},
        {R"({"chains":["direct"]})", Route::Direct},
        {R"({"chains":["picked-server","proxy"]})", Route::Vpn},
        {R"({"chains":["direct","proxy"]})", Route::Direct},
        {R"({"chains":["proxy","vinyl-relay"]})", Route::Vpn},
        {R"({"chains":["unrecognized"]})", Route::Unknown},
        {R"({"chains":["unrecognized","direct"]})", Route::Unknown},
        {R"({"chains":["unrecognized","proxy","foreign-group"]})", Route::Unknown},
        {R"({"rule":"final"})", Route::Unknown},
        {R"json({"rule":"domain(example.test) => route(direct)"})json", Route::Unknown},
        {R"({"chains":[]})", Route::Unknown},
        {R"({"chains":null})", Route::Unknown},
        {R"({"chains":"direct"})", Route::Unknown},
        {R"({"chains":{"first":"direct"}})", Route::Unknown},
        {R"({"chains":[null,"proxy"]})", Route::Unknown},
        {R"({"chains":["","proxy"]})", Route::Unknown},
        {R"({"chains":["direct",12]})", Route::Unknown},
        {R"([])", Route::Unknown},
    };
    for (const auto& [json, expected] : cases) {
        LiveConnection row{
            "private.example.test", "private.exe", connectionRoute(Json::parse(json)), "private rule", 75, 12
        };
        const auto masked = streamview::mask(std::vector<LiveConnection>{row});
        if (row.route != expected || masked[0].route != expected || masked[0].host == row.host ||
            !masked[0].process.empty() || !masked[0].rule.empty() ||
            masked[0].download != row.download || masked[0].upload != row.upload) {
            std::fprintf(stderr, "Traffic route/mask mismatch: %s\n", json);
            return 1;
        }
    }
    std::printf("traffic routes and stream masking: %zu cases passed\n", sizeof(cases) / sizeof(cases[0]));
    return 0;
}

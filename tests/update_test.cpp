// Checks the update rules without the network: version parsing, the release
// list from GitHub's JSON, and how many releases this build is behind.
// Build + run: test.bat (exit code 0 = all passed).
#include "../src/update.h"
#include <stdio.h>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void)
{
    CHECK(UpdVer("v0.0.1") == 1);
    CHECK(UpdVer("0.0.2") == 2);
    CHECK(UpdVer("v0.1.0") > UpdVer("v0.0.99"));
    CHECK(UpdVer("v1.0.0") > UpdVer("v0.9.9"));
    CHECK(UpdVer("latest") == -1);
    CHECK(UpdVer("v1.2") == -1);

    const char *json =
        "[{\"tag_name\": \"v0.0.4\",\"name\":\"x\"},{\"tag_name\":\"v0.0.3\"},"
        "{\"tag_name\":\"nightly\"},{\"tag_name\":\"v0.0.2\"},{\"tag_name\":\"v0.0.1\"}]";
    char tags[256];
    UpdTagsFromJson(json, tags, sizeof tags);
    CHECK(strcmp(tags, "v0.0.4,v0.0.3,v0.0.2,v0.0.1") == 0);

    const char *atom =
        "<feed><entry><id>tag:github.com,2008:Repository/1/v0.0.3</id>"
        "<link rel=\"alternate\" type=\"text/html\" href=\"https://github.com/jhfarhanyt20-coder/BD-DPI/releases/tag/v0.0.3\"/>"
        "<content>see /releases/tag/v0.0.3 &lt;b&gt;</content></entry>"
        "<entry><link rel=\"alternate\" href=\"https://github.com/jhfarhanyt20-coder/BD-DPI/releases/tag/v0.0.2\"/></entry>"
        "<entry><link rel=\"alternate\" href=\"https://github.com/x/y/releases/tag/nightly\"/></entry></feed>";
    UpdTagsFromAtom(atom, tags, sizeof tags);
    if (strcmp(tags, "v0.0.3,v0.0.2") != 0) printf("atom tags: [%s]\n", tags);
    CHECK(strcmp(tags, "v0.0.3,v0.0.2") == 0);

    char newest[40];
    // this build is BDDPI_VERSION_STR; count from a list around it
    long long self = UpdSelf();
    CHECK(self == UpdVer(BDDPI_VERSION_STR));
    char list[256];
    // up to date
    snprintf(list, sizeof list, "v%s", BDDPI_VERSION_STR);
    CHECK(UpdBehind(list, newest, sizeof newest) == 0 && newest[0] == 0);
    // one newer release: an update is offered, the app still works
    CHECK(UpdBehind("v99.0.1", newest, sizeof newest) == 1 && strcmp(newest, "v99.0.1") == 0);
    CHECK(UpdBehind("v99.0.1", newest, sizeof newest) < UPD_BLOCK_AT);
    // two newer releases: blocked until updated, newest is the target
    CHECK(UpdBehind("v99.0.2,v99.0.1,v0.0.0", newest, sizeof newest) == 2 && strcmp(newest, "v99.0.2") == 0);
    CHECK(UpdBehind("v99.0.2,v99.0.1", newest, sizeof newest) >= UPD_BLOCK_AT);
    // nothing known yet (never online): never blocked
    CHECK(UpdBehind("", newest, sizeof newest) == 0);

    if (fails) { printf("%d check(s) failed\n", fails); return 1; }
    printf("PASS update rules: versions, release list, behind count, block at %d\n", UPD_BLOCK_AT);
    return 0;
}

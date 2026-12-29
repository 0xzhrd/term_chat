/* crypto_test.c : checks src/cpace.c against the official test vectors of
 * draft-irtf-cfrg-cpace-21 (appendix B.1, CPACE-X25519-SHA512). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpace.h"
#include "monocypher.h"

static int s_failed = 0;

static void check(int ok, const char *what)
{
    printf("  %s  %s\n", ok ? "ok" : "FAIL", what);
    if(!ok)
        s_failed = 1;
}

static size_t unhex(uint8_t *out, const char *hex)
{
    size_t n = strlen(hex) / 2;
    for(size_t i = 0; i < n; i++)
    {
        char pair[3] = {hex[2 * i], hex[2 * i + 1], '\0'};
        out[i] = (uint8_t)strtoul(pair, NULL, 16);
    }
    return n;
}

static int equals(const uint8_t *got, size_t len, const char *hex)
{
    uint8_t want[64];
    return unhex(want, hex) == len && memcmp(got, want, len) == 0;
}

int main(void)
{
    printf("CPace test vectors (draft-irtf-cfrg-cpace-21, B.1)\n");

    uint8_t prs[32], ci[64], sid[32], ya_secret[32], yb_secret[32];
    Bytes b_prs = {prs, unhex(prs, "50617373776F7264")};
    Bytes b_ci  = {ci,  unhex(ci, "0B415F696E69746961746F720B425F726573706F6E646572")};
    Bytes b_sid = {sid, unhex(sid, "7E4B4791D6A8EF019B936C79FB7F2C57")};
    Bytes ada   = {(const uint8_t *)"ADa", 3};
    Bytes adb   = {(const uint8_t *)"ADb", 3};
    unhex(ya_secret, "21B4F4BD9E64ED355C3EB676A28EBEDAF6D8F17BDC365995B319097153044080");
    unhex(yb_secret, "848B0779FF415F0AF4EA14DF9DD1D3C29AC41D836C7808896C4EBA19C51AC40A");

    uint8_t g[32], ya[32], yb[32], isk_a[64], isk_b[64];
    cpace_generator(g, b_prs, b_ci, b_sid);
    check(equals(g, 32, "D04BF6D41F6A289632A2E929FA29BEBD51092512A7829FDDE7D314B62F05A73F"),
          "generator g");

    crypto_x25519(ya, ya_secret, g);
    crypto_x25519(yb, yb_secret, g);
    check(equals(ya, 32, "1D13C89278CDADD826F6D8D7F887701430F8380DDC17611CDD6DC989CE0C9F32"), "Ya");
    check(equals(yb, 32, "248CCCF6D5CDC3646F0AD593F9E6CEF4E69D4945F8372E623512ECEA32185623"), "Yb");

    static const char ISK_IR[] =
        "6E19B875F7A561D6B3CA3DBB9EF42AC55DE3E717881018204B8922B4D5E53BB2"
        "AA82C300BEA7B65D2B671DA71922DDF6472301B79BC270ADFA8BF413285F2263";
    int rc_a = cpace_isk(isk_a, ya_secret, yb, b_sid, ya, ada, yb, adb);
    int rc_b = cpace_isk(isk_b, yb_secret, ya, b_sid, ya, ada, yb, adb);
    check(rc_a == 0 && equals(isk_a, 64, ISK_IR), "ISK, initiator side");
    check(rc_b == 0 && equals(isk_b, 64, ISK_IR), "ISK, responder side");

    /* Shares that MUST trigger an abort ("low order points" u0-u5 and u7). */
    static const char *const LOW_ORDER[] = {
        "0000000000000000000000000000000000000000000000000000000000000000",
        "0100000000000000000000000000000000000000000000000000000000000000",
        "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
        "e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800",
        "5f9c95bca3508c24b1d0b1559c83ef5b04445cc4581c8e86d8224eddd09f1157",
        "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
        "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
    };
    int all_rejected = 1;
    for(size_t i = 0; i < sizeof(LOW_ORDER) / sizeof(LOW_ORDER[0]); i++)
    {
        uint8_t bad[32], isk[64];
        unhex(bad, LOW_ORDER[i]);
        if(cpace_isk(isk, ya_secret, bad, b_sid, ya, ada, bad, adb) != -1)
            all_rejected = 0;
    }
    check(all_rejected, "all low-order shares are refused");

    /* Tags of the two roles must differ even for identical shares. */
    uint8_t tag_a[64], tag_b[64];
    cpace_tag(tag_a, isk_a, b_sid, ya, ada);
    cpace_tag(tag_b, isk_a, b_sid, ya, adb);
    check(memcmp(tag_a, tag_b, 64) != 0, "confirmation tags are bound to the role");

    printf("%s\n", s_failed ? "CRYPTO TESTS FAILED" : "CRYPTO TESTS PASSED");
    return s_failed;
}

#include <iostream>
#include <string>
#include <string_view>

#include "chrome/browser/ui/zan/zan_copy_url_policy.h"

namespace {

int g_failures = 0;

void ExpectEq(std::string_view actual,
              std::string_view expected,
              std::string_view label) {
  if (actual != expected) {
    ++g_failures;
    std::cerr << "FAIL [" << label << "]\n"
              << "  expected: \"" << expected << "\"\n"
              << "  actual:   \"" << actual << "\"\n";
  }
}

void TestCommonTrackingParams() {
  using zan::StripTrackingParams;

  ExpectEq(
      StripTrackingParams(
          "https://example.com/post?utm_source=x&utm_medium=social&"
          "utm_campaign=launch&utm_term=browser&utm_content=btn&utm_id=42"),
      "https://example.com/post",
      "all utm_* params removed and trailing ? stripped");

  ExpectEq(
      StripTrackingParams(
          "https://www.bilibili.com/video/BV1xx411c7mD/?p=2&vd_source=deadbeef&spm_id_from=333&spm=a1.b2"),
      "https://www.bilibili.com/video/BV1xx411c7mD/?p=2&spm_id_from=333",
      "Bilibili preserves p while stripping vd_source and spm");

  ExpectEq(
      StripTrackingParams(
          "https://shop.example.com/item?id=99&fbclid=IwAR0123&gclid=Cj0KCQ&"
          "gbraid=0AAAA&wbraid=0BBBB&dclid=111&msclkid=222&yclid=333"),
      "https://shop.example.com/item?id=99",
      "ad click IDs stripped while preserving id");

  ExpectEq(
      StripTrackingParams(
          "https://news.example.com/a?igshid=1&mc_cid=2&mc_eid=3&_hsenc=4&"
          "_hsmi=5&mkt_tok=6&vero_id=7&oly_enc_id=8&oly_anon_id=9&twclid=10&"
          "ttclid=11&rb_clickid=13&wickedid=14&zanpid=15"),
      "https://news.example.com/a",
      "all known global cross-site tracking keys stripped");
}

void TestDomainScopedParams() {
  using zan::CleanCopyUrl;
  using zan::StripTrackingParams;

  // `si` stripped on confirmed YouTube and Spotify share domains.
  ExpectEq(
      StripTrackingParams(
          "https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=43s&si=abc123XYZ"),
      "https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=43s",
      "www.youtube.com strips si and keeps v/t");

  ExpectEq(
      StripTrackingParams("https://youtube.com/watch?v=dQw4w9WgXcQ&si=xyz"),
      "https://youtube.com/watch?v=dQw4w9WgXcQ",
      "bare youtube.com strips si");

  ExpectEq(
      StripTrackingParams(
          "https://music.youtube.com/watch?v=abc&si=music123&list=PL1"),
      "https://music.youtube.com/watch?v=abc&list=PL1",
      "music.youtube.com strips si and keeps v/list");

  ExpectEq(
      StripTrackingParams("https://youtu.be/dQw4w9WgXcQ?si=xyz&t=42"),
      "https://youtu.be/dQw4w9WgXcQ?t=42",
      "youtu.be strips si and keeps t=42");

  ExpectEq(
      StripTrackingParams("https://open.spotify.com/track/123?si=abc"),
      "https://open.spotify.com/track/123",
      "open.spotify.com strips si");

  ExpectEq(
      StripTrackingParams("https://spotify.link/abc123?si=xyz&utm_source=copy"),
      "https://spotify.link/abc123",
      "spotify.link strips si and utm_source");

  ExpectEq(
      StripTrackingParams("HTTPS://WWW.YOUTUBE.COM:443/watch?v=1&SI=abc"),
      "HTTPS://WWW.YOUTUBE.COM:443/watch?v=1",
      "host matching ignores case and port");

  // `si` MUST be preserved on Azure Storage SAS URLs and general domains.
  ExpectEq(
      CleanCopyUrl(
          "https://acct.blob.core.windows.net/container/file.pdf?"
          "sv=2022-11-02&si=read&sr=b&sig=abc"),
      "https://acct.blob.core.windows.net/container/file.pdf?"
      "sv=2022-11-02&si=read&sr=b&sig=abc",
      "Azure Storage SAS URL preserves si=read");

  ExpectEq(
      StripTrackingParams("https://example.com/page?si=123"),
      "https://example.com/page?si=123",
      "general domain preserves si");

  ExpectEq(
      StripTrackingParams("https://notyoutube.com/watch?si=123"),
      "https://notyoutube.com/watch?si=123",
      "suffix-spoofed youtube domain preserves si");

  ExpectEq(
      StripTrackingParams("https://evil-youtu.be/v?si=123"),
      "https://evil-youtu.be/v?si=123",
      "suffix-spoofed youtu.be domain preserves si");

  ExpectEq(
      StripTrackingParams("https://myopen.spotify.com/track/1?si=123"),
      "https://myopen.spotify.com/track/1?si=123",
      "prefix-spoofed open.spotify.com preserves si");

  // `ref_src` and `ref_url` stripped only on Twitter/X/Reddit.
  ExpectEq(
      StripTrackingParams(
          "https://x.com/user/status/123?ref_src=twsrc%5Etfw&"
          "ref_url=https%3A%2F%2Fnews.example%2F1&s=20"),
      "https://x.com/user/status/123?s=20",
      "x.com strips ref_src and ref_url while preserving s=20");

  ExpectEq(
      StripTrackingParams(
          "https://mobile.twitter.com/user/status/123?ref_src=twsrc&ref_url=https%3A%2F%2Fa.test"),
      "https://mobile.twitter.com/user/status/123",
      "twitter.com subdomain strips ref_src and ref_url");

  ExpectEq(
      StripTrackingParams(
          "https://www.reddit.com/r/cpp/comments/abc?ref_src=share&ref_url=https%3A%2F%2Fa.test&context=3"),
      "https://www.reddit.com/r/cpp/comments/abc?context=3",
      "reddit.com strips ref_src and ref_url while preserving context");

  // Ambiguous params (`ref_url`, `ref_src`, `s_cid`) preserved on business sites.
  ExpectEq(
      StripTrackingParams(
          "https://auth.example.com/login?ref_url=https%3A%2F%2Fapp.example.com%2Fdash&"
          "ref_src=sso&s_cid=cust42"),
      "https://auth.example.com/login?ref_url=https%3A%2F%2Fapp.example.com%2Fdash&"
      "ref_src=sso&s_cid=cust42",
      "business login/redirect preserves ref_url, ref_src, and s_cid");
}

void TestCleanCopyUrlLines() {
  using zan::CleanCopyUrlLines;

  const std::string input =
      "https://youtu.be/dQw4w9WgXcQ?si=xyz&t=42\n"
      "https://acct.blob.core.windows.net/c/f?sv=2022-11-02&si=read&sr=b&sig=abc\n"
      "https://open.spotify.com/track/123?si=abc\n"
      "https://example.com/p?id=7&utm_source=share&fbclid=9";
  const std::string expected =
      "https://youtu.be/dQw4w9WgXcQ?t=42\n"
      "https://acct.blob.core.windows.net/c/f?sv=2022-11-02&si=read&sr=b&sig=abc\n"
      "https://open.spotify.com/track/123\n"
      "https://example.com/p?id=7";

  ExpectEq(CleanCopyUrlLines(input), expected,
           "multi-line URL cleaning preserves order and Azure SAS si");

  ExpectEq(
      CleanCopyUrlLines(
          "https://example.com/a?utm_source=1\r\nchrome://settings/?utm_source=2"),
      "https://example.com/a\r\nchrome://settings/?utm_source=2",
      "multi-line preserves CRLF and non-http lines verbatim");
}

void TestResolveSidebarCopyText() {
  using zan::ResolveSidebarCopyText;

  // Generic copyText (calculator result or plain text with utm_source): verbatim.
  ExpectEq(ResolveSidebarCopyText("64.0", /*clean_url=*/false,
                                  /*clean_url_lines=*/false),
           "64.0", "generic copyText calculator result untouched");
  ExpectEq(ResolveSidebarCopyText(
               "https://example.com/docs?utm_source=mail&fbclid=123",
               /*clean_url=*/false, /*clean_url_lines=*/false),
           "https://example.com/docs?utm_source=mail&fbclid=123",
           "generic copyText URL-like text untouched without flag");

  // Single URL copyText with cleanUrl=true.
  ExpectEq(ResolveSidebarCopyText("https://youtu.be/dQw4w9WgXcQ?si=xyz&t=42",
                                  /*clean_url=*/true,
                                  /*clean_url_lines=*/false),
           "https://youtu.be/dQw4w9WgXcQ?t=42",
           "sidebar copyText cleanUrl=true strips YouTube si and keeps t=42");
  ExpectEq(
      ResolveSidebarCopyText(
          "https://acct.blob.core.windows.net/c/f?sv=2022-11-02&si=read&sr=b&sig=abc",
          /*clean_url=*/true, /*clean_url_lines=*/false),
      "https://acct.blob.core.windows.net/c/f?sv=2022-11-02&si=read&sr=b&sig=abc",
      "sidebar copyText cleanUrl=true preserves Azure SAS si");

  // Multi-line copyText with cleanUrlLines=true.
  ExpectEq(
      ResolveSidebarCopyText(
          "https://youtu.be/dQw4w9WgXcQ?si=xyz&t=42\n"
          "https://acct.blob.core.windows.net/c/f?sv=2022-11-02&si=read&sr=b&sig=abc\n"
          "https://open.spotify.com/track/123?si=abc",
          /*clean_url=*/false, /*clean_url_lines=*/true),
      "https://youtu.be/dQw4w9WgXcQ?t=42\n"
      "https://acct.blob.core.windows.net/c/f?sv=2022-11-02&si=read&sr=b&sig=abc\n"
      "https://open.spotify.com/track/123",
      "sidebar copyText cleanUrlLines=true cleans each line and preserves Azure SAS si");
}

void TestMixedOrderEncodingAndBusinessParams() {
  using zan::StripTrackingParams;

  // Preserve exact parameter order, values, and percent-encoding.
  ExpectEq(
      StripTrackingParams(
          "https://search.example.com/results?q=hello%20world%26more&"
          "utm_source=newsletter&page=3&tab=docs&fbclid=abc&lang=en-US&"
          "redirect=https%3A%2F%2Fapp.example.com%2Fcb%3Fa%3D1"),
      "https://search.example.com/results?q=hello%20world%26more&"
      "page=3&tab=docs&lang=en-US&"
      "redirect=https%3A%2F%2Fapp.example.com%2Fcb%3Fa%3D1",
      "mixed business + tracking params keep order and percent-encoding");

  // OAuth / navigation business params must never be stripped.
  ExpectEq(
      StripTrackingParams(
          "https://auth.example.com/callback?code=xyz&state=s123&id=7&v=2&t=10&"
          "p=1&page=4&tab=home&redirect=%2Fdash&lang=ja&q=test"),
      "https://auth.example.com/callback?code=xyz&state=s123&id=7&v=2&t=10&"
      "p=1&page=4&tab=home&redirect=%2Fdash&lang=ja&q=test",
      "business parameters untouched");

  // Bare "utm_" with no suffix is not treated as utm_* tracking key.
  ExpectEq(StripTrackingParams("https://example.com/?utm_=keep"),
           "https://example.com/?utm_=keep",
           "bare utm_ key preserved");
}

void TestFragmentsAndCaseInsensitivity() {
  using zan::StripTrackingParams;

  ExpectEq(
      StripTrackingParams(
          "https://example.com/docs/guide?UTM_SOURCE=Mail&FbClId=999#install"),
      "https://example.com/docs/guide#install",
      "all tracking stripped with mixed case preserves #fragment and drops ?");

  ExpectEq(
      StripTrackingParams(
          "http://example.com/docs?id=42&UTM_MEDIUM=cpc&GCLID=1#sec-2"),
      "http://example.com/docs?id=42#sec-2",
      "mixed-case tracking keys stripped with http scheme and #fragment");

  ExpectEq(
      StripTrackingParams("HTTPS://EXAMPLE.COM/Path?UTM_CAMPAIGN=Spring&id=1"),
      "HTTPS://EXAMPLE.COM/Path?id=1",
      "uppercase scheme and host preserved while stripping tracking param");

  // '?' inside fragment is part of the fragment, not the query string.
  ExpectEq(
      StripTrackingParams(
          "https://example.com/app#/route?utm_source=spa&fbclid=1"),
      "https://example.com/app#/route?utm_source=spa&fbclid=1",
      "query-like text inside fragment is untouched");

  // Host without trailing slash before '?' still strips cleanly.
  ExpectEq(StripTrackingParams("https://example.com?utm_source=x&fbclid=y"),
           "https://example.com",
           "authority-only URL strips tracking query without adding slash");

  // Valueless tracking param without '=' is stripped cleanly.
  ExpectEq(StripTrackingParams("https://example.com/p?fbclid&id=1"),
           "https://example.com/p?id=1",
           "valueless tracking param stripped");
}

void TestNonHttpAndMalformedFailOpen() {
  using zan::StripTrackingParams;

  const std::string_view kPassThrough[] = {
      "",
      "not a url",
      "about:blank",
      "about:blank?utm_source=x",
      "chrome://settings/?utm_source=x",
      "chrome-native://newtab?fbclid=123",
      "file:///Users/alice/report.html?utm_source=x&gclid=1",
      "mailto:lin@example.com?subject=hello&utm_source=x",
      "data:text/html,<h1>hi</h1>?utm_source=x",
      "javascript:void(0)?utm_source=x",
      "https://",
      "https://?utm_source=x",
      "https://#frag",
      "https://example.com/path?",
      "https://example.com/path?#frag",
      "https://example.com/path?a=1&&b=2&",
  };
  for (const std::string_view input : kPassThrough) {
    ExpectEq(StripTrackingParams(input), input, input);
  }
}

}  // namespace

int main() {
  TestCommonTrackingParams();
  TestDomainScopedParams();
  TestCleanCopyUrlLines();
  TestResolveSidebarCopyText();
  TestMixedOrderEncodingAndBusinessParams();
  TestFragmentsAndCaseInsensitivity();
  TestNonHttpAndMalformedFailOpen();
  if (g_failures > 0) {
    std::cerr << "copy_url_policy_test: " << g_failures << " failure(s)\n";
    return 1;
  }
  std::cout << "COPY_URL_POLICY_TEST_OK\n";
  return 0;
}

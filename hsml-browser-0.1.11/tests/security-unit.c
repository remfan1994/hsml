/* Test source/destination policy directly without network or a terminal. */
#include "control.h"
#include <curl/curl.h>
#include <assert.h>
#include <stdio.h>
int fetch_interrupted(void) { return 0; }
int main(void) {
    char error[256]; Resource r={0};
    assert(curl_global_init(CURL_GLOBAL_DEFAULT)==CURLE_OK);
    r.remote=1; r.url="hsml://example.org/";
    assert(!form_source_allowed(&r,"https://example.org/submit",error,sizeof error));
    r.url="http://example.org/";
    assert(!form_source_allowed(&r,"https://example.org/submit",error,sizeof error));
    r.url="https://example.org/";
    assert(form_source_allowed(&r,"https://other.example/submit",error,sizeof error));
    assert(!form_source_allowed(&r,"hsml://127.0.0.1/submit",error,sizeof error));
    assert(!form_source_allowed(&r,"https://[::1]/submit",error,sizeof error));
    r.url="hsml://127.0.0.1/";
    assert(form_source_allowed(&r,"hsml://127.0.0.1/submit",error,sizeof error));
    r.url="http://[::1]/";
    assert(form_source_allowed(&r,"https://example.org/submit",error,sizeof error));
    r.url="http://127.0.0.1.example.org/";
    assert(!form_source_allowed(&r,"https://example.org/submit",error,sizeof error));
    r.url="http://localhost/";
    assert(!form_source_allowed(&r,"https://example.org/submit",error,sizeof error));
    r.remote=0; r.url="/tmp/document.hsml";
    assert(form_source_allowed(&r,"hsml://127.0.0.1/submit",error,sizeof error));
    assert(!form_destination_allowed("http://example.org/submit",error,sizeof error));
    assert(!form_destination_allowed("https://name:password@example.org/submit",error,sizeof error));
    assert(form_destination_allowed("hsmls://example.org/submit",error,sizeof error));
    assert(!form_destination_allowed("hsmls://name:password@example.org/submit",error,sizeof error));
    assert(!form_destination_allowed("hsmls://example.org//bad",error,sizeof error));
    r.remote=1; r.url="hsmls://example.org/";
    assert(form_source_allowed(&r,"hsmls://other.example/submit",error,sizeof error));
    assert(!form_source_allowed(&r,"hsmls://127.0.0.1/submit",error,sizeof error));
    r.url="hsmls://127.0.0.1/";
    assert(form_source_allowed(&r,"hsmls://127.0.0.1/submit",error,sizeof error));
    assert(!form_source_allowed(&r,"hsml://127.0.0.1/submit",error,sizeof error));
    assert(!form_source_allowed(&r,"http://127.0.0.1/submit",error,sizeof error));
    curl_global_cleanup();
    puts("PASS: 20 form source/destination security assertions"); return 0;
}

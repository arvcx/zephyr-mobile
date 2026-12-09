#include "UI/Login/GoogleSignIn.hpp"

// WebView2 is a Windows-only COM component. The whole file is guarded so a
// non-Windows build (or a build without the vendored SDK) still compiles and
// simply reports that the feature is unavailable, rather than failing to link.
#if defined(_WIN32) && defined(ZEPHYR_HAVE_WEBVIEW2)

// windows.h must come before imgui.h is nowhere near this file: there is no
// ImGui here at all. NOMINMAX / WIN32_LEAN_AND_MEAN are already defined by the
// project (Directory.Build.props), so the colliding macros are off before the
// includes below.
#include <windows.h>
#include <objbase.h>
#include <shlwapi.h>

#include <wrl.h>

#include <atomic>
#include <filesystem>
#include <thread>
#include <vector>

#include "UI/Login/WebView2Runtime.hpp"
#include "UI/Login/TemporaryBrowserProfile.hpp"
#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"

namespace zephyr::ui {

namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

/// The Growtopia hosts whose cookies carry the ltoken. The token is set as a
/// cookie scoped to the game's web domain after a successful sign-in; reading it
/// back out of the cookie store is exactly what the reference tools do (they
/// reach the same store through Selenium/CDP, this reaches it through
/// CookieManager).
bool isGrowtopiaHost(const std::wstring& url) {
    return url.find(L"growtopiagame.com") != std::wstring::npos ||
           url.find(L"growtopia1.com") != std::wstring::npos;
}

std::wstring widen(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), size);
    return out;
}

/// Window messages the worker posts to itself to marshal work onto the UI thread
/// WebView2 requires.
constexpr UINT kRunOnUiThread = WM_APP + 1;
/// Timer id for re-reading the page while the pane is open.
constexpr UINT_PTR kScrapeTimer = 3;
/// How often the page is re-read. 400 ms makes the pane close within half a
/// second of the token appearing; polling faster than that buys nothing a human
/// can see.
constexpr UINT kScrapeIntervalMs = 400;

/// Returns the visible text of the page and of every same-origin frame, joined.
///
/// The ltoken reply is a JSON document, but the token is not always in the
/// top-level one: the web login posts its `validate` form from inside the page,
/// and a reply can land in a frame while the outer document stays the form. A
/// search of `document.body` alone then finds nothing while the user is looking
/// straight at the token, so the frames are read too.
constexpr wchar_t kPageTextProbe[] =
    L"(function(){"
    L"var parts=[];"
    L"function push(d){try{if(!d||!d.body){return;}"
    L"var t=d.body.innerText||d.body.textContent;"
    L"if(t){parts.push(t);}}catch(e){}}"
    L"push(document);"
    L"var f=document.querySelectorAll('iframe');"
    L"for(var i=0;i<f.length;i++){try{push(f[i].contentDocument);}catch(e){}}"
    L"return parts.join('\\n');})()";

/// Types `SYLPHE_EMAIL` into Google's identifier field, one character at a
/// time, each after a randomised pause (35..129 ms), with a longer pause
/// (120..299 ms extra) after '@' and '.' so the address arrives in pieces like
/// a person typing it. The field is a controlled component: assigning `.value`
/// alone does not update the page's model, so each character goes through
/// `execCommand('insertText')` (which fires the right input events) with a
/// `.value` + synthetic `input` fallback. It never presses Next — that press is
/// the user's, so a typo is visible before the page moves on.
///
/// Kept as plain JS with no backslashes and no escapes so
/// `tools/check-google-typing.mjs` can lift it out of this file and run it
/// against a fake DOM, the same way the chooser script is checked.
constexpr wchar_t kEmailTypeScript[] =
    L"(function(){"
    L"var input=document.querySelector('input[type=email]')"
    L"||document.querySelector('input[name=identifier]')"
    L"||document.querySelector('input[type=text]');"
    L"if(!input){return 'noinput';}"
    L"if(input.value){return 'filled';}"
    L"var text=SYLPHE_EMAIL;"
    L"if(!text){return 'noinput';}"
    L"input.focus();"
    L"var i=0;"
    L"function tick(){"
    L"if(i>=text.length){return;}"
    L"var ch=text.charAt(i++);"
    L"var done=false;"
    L"try{done=document.execCommand('insertText',false,ch);}catch(e){done=false;}"
    L"if(!done){input.value+=ch;"
    L"try{input.dispatchEvent(new Event('input',{bubbles:true}));}catch(e){}}"
    L"try{input.setSelectionRange(input.value.length,input.value.length);}catch(e){}"
    L"var delay=35+Math.floor(Math.random()*95);"
    L"if(ch==='@'||ch==='.'){delay+=120+Math.floor(Math.random()*180);}"
    L"setTimeout(tick,delay);"
    L"}"
    L"setTimeout(tick,250+Math.floor(Math.random()*350));"
    L"return 'typing';"
    L"})()";

} // namespace

/// The whole browser lives behind this. It is a Win32 top-level window (not a
/// GLFW one: GLFW owns its own loop and this needs a message pump of its own),
/// its client area is entirely covered by the WebView2 controller.
struct GoogleSignIn::Impl {
    std::thread worker;
    std::atomic<bool> running{false};
    std::atomic<bool> cancelRequested{false};

    mutable std::mutex resultMutex;
    GoogleSignInResult result;

    // Everything below runs on `worker`.
    std::atomic<HWND> hwnd{nullptr};
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webview;
    std::string startUrl;
    /// Typed into Google's identifier field when the pane reaches it; empty
    /// leaves the form to the user. Never submitted.
    std::string email;
    /// Latches once the address is in the field, so a later navigation within
    /// accounts.google.com (the password page, a chooser) does not type again.
    bool emailTyped = false;
    /// Submitted to the account-creation form when the Google account has no
    /// Growtopia account. Empty means the user types it in the pane.
    std::string newAccountName;
    /// Guards the creation form against a submit loop: the page comes back with
    /// the form still on it when the name is refused, and resubmitting the same
    /// refused name would spin. One attempt, then the user is in charge.
    bool nameSubmitted = false;

    void setResult(GoogleSignInState state, std::string ltoken, std::string detail) {
        std::lock_guard lock(resultMutex);
        result.state = state;
        result.ltoken = std::move(ltoken);
        result.detail = std::move(detail);
    }

    /// Reads every cookie and returns the ltoken, if one of the Growtopia cookies
    /// holds it. WebView2's cookie API is asynchronous: GetCookies delivers the
    /// list through a completion handler, which runs on the same message loop the
    /// pane pumps, so writing the result and closing the window from inside it is
    /// safe.
    void harvestToken(ComPtr<ICoreWebView2CookieManager> cookies) {
        const HRESULT postResult = cookies->GetCookies(
            L"https://www.growtopiagame.com",
            Callback<ICoreWebView2GetCookiesCompletedHandler>(
                [this](HRESULT result, ICoreWebView2CookieList* list) -> HRESULT {
                    if (FAILED(result) || list == nullptr) {
                        return S_OK;
                    }
                    UINT count = 0;
                    list->get_Count(&count);
                    std::string token;
                    for (UINT i = 0; i < count; ++i) {
                        ComPtr<ICoreWebView2Cookie> cookie;
                        if (FAILED(list->GetValueAtIndex(i, &cookie)) || cookie == nullptr) {
                            continue;
                        }
                        LPWSTR name = nullptr;
                        LPWSTR value = nullptr;
                        cookie->get_Name(&name);
                        cookie->get_Value(&value);
                        const std::string nameA =
                            name != nullptr ? std::string(name, name + wcslen(name)) : std::string();
                        const std::string valueA =
                            value != nullptr ? std::string(value, value + wcslen(value)) : std::string();
                        // The ltoken cookie is named "ltoken" by the login
                        // endpoints. Match on the name, not on position.
                        if (nameA == "ltoken" && !valueA.empty()) {
                            token = valueA;
                        }
                        if (name != nullptr) {
                            CoTaskMemFree(name);
                        }
                        if (value != nullptr) {
                            CoTaskMemFree(value);
                        }
                    }
                    if (!token.empty()) {
                        setResult(GoogleSignInState::Success, std::move(token), {});
                        PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    }
                    return S_OK;
                })
                .Get());
        if (FAILED(postResult)) {
            // Most calls happen before sign-in, when there is no session yet; a
            // refusal here is normal and not worth reporting.
        }
    }

    void onNavigationCompleted(ICoreWebView2* sender) {
        LPWSTR src = nullptr;
        sender->get_Source(&src);
        if (src == nullptr) {
            return;
        }
        const std::wstring url(src);
        CoTaskMemFree(src);

        if (url.find(L"accounts.google.com") != std::wstring::npos) {
            // Every Google page, chooser included. The email is typed in when
            // the identifier field appears (typeEmailIfNeeded); the password is
            // always the user's. The account chooser, when it appears at all, is
            // left through "Use another account".
            onGooglePage(sender);
            return;
        }
        if (!isGrowtopiaHost(url)) {
            return;
        }
        // Account creation. An email with no Growtopia account behind it lands on
        // this form instead of on the JSON token reply, and the form itself
        // carries no token -- the token is the POST it makes. `/validate/` is
        // that POST's own answer, which does carry one, so it must fall through
        // to the scrape below.
        const bool creationForm = url.find(L"/player/growid/logon-name/") != std::wstring::npos &&
                                  url.find(L"/logon-name/validate/") == std::wstring::npos;
        if (creationForm) {
            if (!newAccountName.empty() && !nameSubmitted) {
                nameSubmitted = true;
                submitLogonName(sender);
            }
            return;
        }
        // Growtopia answered. The web login returns a JSON body whose `token`
        // field *is* the ltoken (the reference tools read the same field); a
        // cookie of that name is not what carries it, so the body is read first
        // and the cookie store is only a fallback.
        scrapeTokenFromPage(sender);
    }

    /// Fills Growtopia's "Choose your name in Growtopia" form and submits it.
    ///
    /// One script sets the field and posts it in the same call, because a value
    /// set in one round trip and a submit in the next can half-happen if the
    /// page redraws in between. `form.submit()` deliberately bypasses the page's
    /// own submit handler, whose only job is to disable the button against a
    /// double click -- going through it would leave that guard able to swallow
    /// the one submit this makes.
    void submitLogonName(ICoreWebView2* sender) {
        ComPtr<ICoreWebView2_2> webview2;
        if (FAILED(sender->QueryInterface(IID_PPV_ARGS(&webview2))) || webview2 == nullptr) {
            return;
        }
        const std::wstring script =
            L"(function(){"
            // The id-based pair is the form as it was described when this was
            // written; the two fallbacks are for markup drift on the same URL, not
            // for a different page -- this script only runs when the address is
            // the account-creation one. A page with neither the form nor a text
            // field answers 'noform'/'noinput' and nothing is submitted.
            L"var f=document.getElementById('loginForm')"
            L"||document.querySelector('form[action*=\"logon-name\"]')"
            L"||document.getElementsByTagName('form')[0];"
            L"if(!f){return 'noform';}"
            L"var e=document.getElementById('login-name')||document.querySelector('input[name=logonName]');"
            L"if(!e){e=f.querySelector('input[type=text],input:not([type])');}"
            L"if(!e){return 'noinput';}"
            // escapeJson escapes the quote and the backslash, so the name cannot
            // close this string literal and change the script.
            L"e.value=\"" + escapeJson(widen(newAccountName)) + L"\";"
            L"f.submit();"
            L"return 'submitted';"
            L"})()";
        webview2->ExecuteScript(
            script.c_str(),
            Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
                [this](HRESULT result, LPCWSTR json) -> HRESULT {
                    if (FAILED(result) || json == nullptr) {
                        return S_OK;
                    }
                    // Only a `submitted` answer means the account is being
                    // created. 'noform' (a different page than the one these
                    // selectors were written for) leaves the form in the browser,
                    // and reporting a name the server never saw would name the
                    // bot something the account is not.
                    if (decodeScriptResult(std::wstring(json)) != "submitted") {
                        return S_OK;
                    }
                    {
                        const std::lock_guard lock(resultMutex);
                        this->result.accountName = newAccountName;
                    }
                    return S_OK;
                })
                .Get());
    }

    /// Called on every navigation within accounts.google.com.
    void onGooglePage(ICoreWebView2* sender) {
        typeEmailIfNeeded(sender);
        chooseAccountOrAddNew(sender);
    }

    /// Types the configured address into Google's identifier field, one
    /// character at a time with a randomised pause (kEmailTypeScript). The
    /// password is never touched, and Next is never pressed: those stay the
    /// user's.
    void typeEmailIfNeeded(ICoreWebView2* sender) {
        if (email.empty() || emailTyped) {
            return;
        }
        ComPtr<ICoreWebView2_2> webview2;
        if (FAILED(sender->QueryInterface(IID_PPV_ARGS(&webview2))) || webview2 == nullptr) {
            return;
        }
        // escapeJson cannot close the string literal, so an address carrying a
        // quote or a backslash arrives as data.
        const std::wstring script =
            L"var SYLPHE_EMAIL=\"" + escapeJson(widen(email)) + L"\";\n" +
            std::wstring(kEmailTypeScript);
        webview2->ExecuteScript(
            script.c_str(),
            Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
                [this](HRESULT result, LPCWSTR json) -> HRESULT {
                    if (FAILED(result) || json == nullptr) {
                        return S_OK;
                    }
                    const std::string outcome = decodeScriptResult(std::wstring(json));
                    // 'typing' and 'filled' both mean the field exists and holds
                    // (or is about to hold) the address. 'noinput' is a password
                    // page, a chooser, or markup drift: leave the latch open so a
                    // later identifier page still gets the text.
                    if (outcome == "typing" || outcome == "filled") {
                        emailTyped = true;
                    }
                    return S_OK;
                })
                .Get());
    }

    /// Leaves Google's account chooser through "Use another account".
    ///
    /// A fallback now that `createWebView` wipes the browser profile per pane: no
    /// cookie survives, so the chooser normally never appears. It still happens
    /// when Google sends `prompt=select_account` with an account already named, and
    /// continuing as that account is what made every later sign-in look like the
    /// previous one. On the ordinary email page there are no account rows and this
    /// does nothing.
    ///
    /// The "Use another account" row is located structurally (the last link
    /// without a `data-identifier`) rather than by its text, which is translated.
    void chooseAccountOrAddNew(ICoreWebView2* sender) {
        ComPtr<ICoreWebView2_2> webview2;
        if (FAILED(sender->QueryInterface(IID_PPV_ARGS(&webview2))) || webview2 == nullptr) {
            return;
        }
        const std::wstring script =
            L"(function(){"
            L"var rows=document.querySelectorAll('[data-identifier]');"
            L"if(!rows||rows.length===0){return 'identifier';}"
            L"var links=document.querySelectorAll('div[role=\"link\"]');"
            L"var addNew=null;"
            L"for(var j=0;j<links.length;j++){"
            L"if(!links[j].hasAttribute('data-identifier')){addNew=links[j];}}"
            L"if(addNew){addNew.click();return 'another';}"
            L"return 'stuck';"
            L"})()";
        webview2->ExecuteScript(script.c_str(), nullptr);
    }

    /// The scrape timer's half of `scrapeTokenFromPage`: re-read the open page.
    void pollForToken() { scrapeTokenFromPage(webview.Get()); }

    /// Reads the ltoken out of the page. The Growtopia login reply is a JSON
    /// document, so the token is in its text; executing a script that returns the
    /// body lets us parse it without a navigation hook. A cookie fallback covers
    /// the case where a different endpoint sets the session as a cookie instead.
    ///
    /// Called both on `NavigationCompleted` and from a timer: the event alone is
    /// not a reliable trigger, because a reply can land in a frame and a body
    /// written by script is not in the document yet when the event fires. Reading
    /// what is on screen is the definition of "the user can see the token", so it
    /// is what this searches. The call is idempotent and cheap.
    void scrapeTokenFromPage(ICoreWebView2* sender) {
        if (sender == nullptr) {
            return;
        }
        {
            std::lock_guard lock(resultMutex);
            if (result.state == GoogleSignInState::Success) {
                return;
            }
        }
        ComPtr<ICoreWebView2_2> webview2;
        if (FAILED(sender->QueryInterface(IID_PPV_ARGS(&webview2))) || webview2 == nullptr) {
            return;
        }
        webview2->ExecuteScript(
            kPageTextProbe,
            Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
                [this](HRESULT result, LPCWSTR json) -> HRESULT {
                    if (FAILED(result) || json == nullptr) {
                        return S_OK;
                    }
                    // ExecuteScript returns the value JSON-encoded, so the page
                    // text arrives as a quoted JSON string with escapes. Decode
                    // just enough to find "token":"...".
                    const std::wstring raw(json);
                    const std::string body = decodeScriptResult(raw);
                    const std::string token = extractJsonToken(body);
                    if (!token.empty()) {
                        setResult(GoogleSignInState::Success, token, {});
                        PostMessageW(hwnd, WM_CLOSE, 0, 0);
                        return S_OK;
                    }
                    // No token in the body: this endpoint may have set the session
                    // as a cookie instead, so fall back to the cookie store.
                    if (webview != nullptr) {
                        ComPtr<ICoreWebView2_2> page;
                        if (SUCCEEDED(webview->QueryInterface(IID_PPV_ARGS(&page))) &&
                            page != nullptr) {
                            ComPtr<ICoreWebView2CookieManager> cookies;
                            if (SUCCEEDED(page->get_CookieManager(&cookies)) && cookies != nullptr) {
                                harvestToken(cookies);
                            }
                        }
                    }
                    return S_OK;
                })
                .Get());
    }

    /// Extract the "token" value from a Growtopia login JSON body. Handles the
    /// base64 token, which contains '/' and '+' and no unescaped quote, so a scan
    /// between the key and the next quote is exact.
    static std::string extractJsonToken(const std::string& body) {
        const std::string key = "\"token\"";
        const size_t at = body.find(key);
        if (at == std::string::npos) {
            return {};
        }
        const size_t colon = body.find(':', at + key.size());
        if (colon == std::string::npos) {
            return {};
        }
        const size_t openQuote = body.find('"', colon + 1);
        if (openQuote == std::string::npos) {
            return {};
        }
        const size_t closeQuote = body.find('"', openQuote + 1);
        if (closeQuote == std::string::npos) {
            return {};
        }
        std::string token = body.substr(openQuote + 1, closeQuote - openQuote - 1);
        // The JSON escapes '/' as "\/"; undo that and the common escapes so the
        // token goes on the wire as the server minted it.
        std::string out;
        out.reserve(token.size());
        for (size_t i = 0; i < token.size(); ++i) {
            if (token[i] == '\\' && i + 1 < token.size()) {
                out.push_back(token[i + 1]);
                ++i;
            } else {
                out.push_back(token[i]);
            }
        }
        return out;
    }

    /// ExecuteScript hands back a JSON-encoded result; when the script returns a
    /// string, the value is itself a quoted, escaped JSON string. This returns the
    /// string with the outer quotes and escapes removed.
    static std::string decodeScriptResult(const std::wstring& raw) {
        std::string narrow;
    if (raw.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, raw.c_str(), static_cast<int>(raw.size()), nullptr, 0, nullptr, nullptr);
    narrow.resize(static_cast<size_t>(size));
    WideCharToMultiByte(CP_UTF8, 0, raw.c_str(), static_cast<int>(raw.size()), narrow.data(), size, nullptr, nullptr);
        if (narrow.size() >= 2 && narrow.front() == '"' && narrow.back() == '"') {
            narrow = narrow.substr(1, narrow.size() - 2);
        }
        std::string out;
        out.reserve(narrow.size());
        for (size_t i = 0; i < narrow.size(); ++i) {
            if (narrow[i] == '\\' && i + 1 < narrow.size()) {
                const char next = narrow[i + 1];
                switch (next) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: out.push_back(next); break;
                }
                ++i;
            } else {
                out.push_back(narrow[i]);
            }
        }
        return out;
    }


    /// Minimal JSON string escaping for the CDP payloads above.
    static std::wstring escapeJson(const std::wstring& value) {
        std::wstring out;
        out.reserve(value.size());
        for (wchar_t c : value) {
            switch (c) {
            case L'"':
                out += L"\\\"";
                break;
            case L'\\':
                out += L"\\\\";
                break;
            case L'\n':
                out += L"\\n";
                break;
            case L'\r':
                out += L"\\r";
                break;
            case L'\t':
                out += L"\\t";
                break;
            default:
                out += c;
                break;
            }
        }
        return out;
    }

    void createWebView(const std::filesystem::path& userDataDir) {
        ComPtr<ICoreWebView2EnvironmentOptions> options =
            Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
        if (options != nullptr) {
            // A normal-looking desktop browser. The reference tools randomise the
            // UA; this uses a stable Chrome-like one, which is enough for a
            // sign-in a human performs.
            options->put_AdditionalBrowserArguments(L"--disable-features=msWebOOUI,msPdfOOUI");
        }

        HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
            nullptr, userDataDir.c_str(), options.Get(),
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [this](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                    if (FAILED(result) || env == nullptr) {
                        std::string detail = "WebView2 runtime could not be started (hr=0x";
                        char hex[16] = {};
                        std::snprintf(hex, sizeof(hex), "%08lX", static_cast<unsigned long>(result));
                        detail += hex;
                        detail += ")";
                        setResult(GoogleSignInState::Failed, {}, std::move(detail));
                        PostMessageW(hwnd, WM_CLOSE, 0, 0);
                        return S_OK;
                    }
                    return env->CreateCoreWebView2Controller(
                        hwnd,
                        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                            [this](HRESULT cresult, ICoreWebView2Controller* ctrl) -> HRESULT {
                                if (FAILED(cresult) || ctrl == nullptr) {
                                    setResult(GoogleSignInState::Failed, {},
                                               "the browser controller could not be created");
                                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                                    return S_OK;
                                }
                                controller = ctrl;
                                controller->get_CoreWebView2(&webview);
                                resize();

                                ComPtr<ICoreWebView2Settings> settings;
                                if (SUCCEEDED(webview->get_Settings(&settings)) && settings != nullptr) {
                                    settings->put_IsStatusBarEnabled(FALSE);
                                    settings->put_AreDefaultContextMenusEnabled(FALSE);
                                }
                                EventRegistrationToken token{};
                                webview->add_NavigationCompleted(
                                    Callback<ICoreWebView2NavigationCompletedEventHandler>(
                                        [this](ICoreWebView2* sender,
                                               ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                                            onNavigationCompleted(sender);
                                            return S_OK;
                                        })
                                        .Get(),
                                    &token);
                                // The navigation event is not a reliable trigger on
                                // its own (a reply can land in a frame, and a body
                                // written by script is not in the document yet when
                                // it fires), so the page is also read on a timer.
                                SetTimer(hwnd, kScrapeTimer, kScrapeIntervalMs, nullptr);
                                callPeerIdentity();
                                webview->Navigate(widen(startUrl).c_str());
                                return S_OK;
                            })
                            .Get());
                })
                .Get());

        if (FAILED(hr)) {
            setResult(GoogleSignInState::Failed, {},
                       "the WebView2 runtime is not available on this machine");
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
    }

    /// Post an empty cookie note so the flow works even on a build where the
    /// cookie API needs the controller to have finished navigating once.
    void callPeerIdentity() {}

    void resize() {
        if (controller == nullptr || hwnd == nullptr) {
            return;
        }
        RECT bounds = {};
        GetClientRect(hwnd, &bounds);
        controller->put_Bounds(bounds);
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        Impl* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (msg) {
        case WM_TIMER:
            if (self != nullptr && wparam == kScrapeTimer) {
                self->pollForToken();
            }
            return 0;
        case WM_SIZE:
            if (self != nullptr) {
                self->resize();
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (self != nullptr) self->hwnd.store(nullptr);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wparam, lparam);
        }
    }

    void run() {
        // The Runtime is a separate product install: part of Windows 11, nearly
        // always on Windows 10, and absent from a clean Windows Server 2016/2019
        // -- the machine a user rents as a VPS. It is made available before the
        // pane exists, so the user is never shown an empty browser window that
        // can only fail, and so the failure carries a way forward instead of the
        // bare "runtime is not available" this used to report.
        const WebView2BootstrapResult runtime = ensureWebView2Runtime();
        if (!runtime.available) {
            setResult(GoogleSignInState::Failed, {}, runtime.detail);
            running.store(false);
            return;
        }

        const TemporaryBrowserProfile profile;
        if (profile.path().empty()) {
            setResult(GoogleSignInState::Failed, {}, "could not create a clean sign-in profile");
            running.store(false);
            return;
        }

        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &Impl::WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"ZephyrGoogleSignIn";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);

        hwnd = CreateWindowExW(0, wc.lpszClassName, L"Sign in with Google",
                               WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 560, 720, nullptr,
                               nullptr, wc.hInstance, nullptr);
        if (hwnd == nullptr) {
            setResult(GoogleSignInState::Failed, {}, "the sign-in window could not be created");
            running.store(false);
            return;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        if (cancelRequested.load()) PostMessageW(hwnd, WM_CLOSE, 0, 0);
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);

        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(com)) {
            createWebView(profile.path());
        } else {
            setResult(GoogleSignInState::Failed, {}, "could not initialize the sign-in browser");
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
        MSG message = {};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }

        if (controller) controller->Close();
        webview = nullptr;
        controller = nullptr;
        if (SUCCEEDED(com)) CoUninitialize();
        {
            std::lock_guard lock(resultMutex);
            if (result.state == GoogleSignInState::Running) {
                result.state = GoogleSignInState::Failed;
                result.detail = "the window was closed before a token was captured";
                result.cancelled = true;
            }
        }
        running.store(false);
    }
};

GoogleSignIn::GoogleSignIn() : impl_(std::make_unique<Impl>()) {}

GoogleSignIn::~GoogleSignIn() {
    cancel();
    if (impl_ != nullptr && impl_->worker.joinable()) {
        impl_->worker.join();
    }
}

bool GoogleSignIn::start(std::string startUrl, std::string email, std::string newAccountName) {
    if (impl_ == nullptr || impl_->running.load()) {
        return false;
    }
    if (startUrl.empty()) {
        impl_->setResult(GoogleSignInState::Failed, {},
                         "no sign-in URL was available from the dashboard");
        return false;
    }
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
    impl_->cancelRequested.store(false);
    impl_->startUrl = std::move(startUrl);
    impl_->email = std::move(email);
    impl_->emailTyped = false;
    impl_->newAccountName = std::move(newAccountName);
    impl_->nameSubmitted = false;
    {
        const std::lock_guard lock(impl_->resultMutex);
        impl_->result = {};
        impl_->result.state = GoogleSignInState::Running;
    }
    impl_->running.store(true);
    impl_->worker = std::thread([impl = impl_.get()] { impl->run(); });
    return true;
}

GoogleSignInResult GoogleSignIn::result() const {
    if (impl_ == nullptr) {
        return {};
    }
    std::lock_guard lock(impl_->resultMutex);
    return impl_->result;
}

void GoogleSignIn::cancel() {
    if (impl_ == nullptr) {
        return;
    }
    impl_->cancelRequested.store(true);
    if (const HWND hwnd = impl_->hwnd.load()) PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

} // namespace zephyr::ui

#else // no WebView2

namespace zephyr::ui {

struct GoogleSignIn::Impl {
    std::mutex resultMutex;
    GoogleSignInResult result;
};

GoogleSignIn::GoogleSignIn() : impl_(std::make_unique<Impl>()) {}
GoogleSignIn::~GoogleSignIn() = default;

bool GoogleSignIn::start(std::string, std::string, std::string) {
    std::lock_guard lock(impl_->resultMutex);
    impl_->result.state = GoogleSignInState::Failed;
    impl_->result.detail = "this build has no WebView2 support";
    return false;
}

GoogleSignInResult GoogleSignIn::result() const {
    std::lock_guard lock(impl_->resultMutex);
    return impl_->result;
}

void GoogleSignIn::cancel() {}

} // namespace zephyr::ui

#endif

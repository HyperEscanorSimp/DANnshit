#pragma once
#include <atomic>
#include <string>
#include <vector>

struct SearchEngine {
  const char *id, *name, *page;  // page is the browser search URL prefix
};
const std::vector<SearchEngine> &search_engines();
const SearchEngine &search_engine(const std::string &id);

struct Browser {
  std::string id, name, path;
};
// The default browser followed by the installed ones.
std::vector<Browser> browsers();

struct WebResult {
  std::string title, url, snippet;
};

std::string url_encode(const std::string &s);
// Text of an HTML fragment with tags removed and entities decoded.
std::string html_text(const std::string &html);
std::vector<WebResult> parse_results(const std::string &engine, const std::string &body);
// Fetches results. `used` is the engine that answered, which may be a fallback.
std::vector<WebResult> web_search(const std::string &engine, const std::string &query, std::string &used, std::string &error,
                                  std::atomic<int> *pid = nullptr, const std::atomic<bool> *cancel = nullptr);
// The query in a chat message that asks for a web search, or "".
std::string web_query(const std::string &text);
bool safe_url(const std::string &url);

// Content from the web or an upload is stored in the chat with this marker.
inline constexpr const char *kUntrusted = "[Untrusted content]";
// Removes control characters and model markup from outside content.
std::string clean_untrusted(const std::string &text, size_t limit);

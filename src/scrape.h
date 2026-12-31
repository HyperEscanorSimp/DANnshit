// Collects a dataset from a website: the readable story text of pages under a link, or the data files they link to.
#pragma once
#include <atomic>
#include <functional>
#include <string>
#include <vector>

struct WebPage {
  std::string body, url, type;  // url is where redirects ended up
};
// Downloads one https URL of at most `limit` bytes.
using WebFetch = std::function<bool(const std::string &url, size_t limit, WebPage &page)>;
// `part` is where a download is kept until it has been read.
WebFetch curl_fetch(std::atomic<int> *pid, const std::string &part);

struct Scrape {
  std::string error;
  int pages = 0, data_files = 0;
};
// Title and readable story text from an HTML page, with tags, scripts, styles and page chrome removed.
std::string story_text(const std::string &html);

// Saves up to `max_pages` pages from the same site and section as `url` into `dir` as readable story text.
// When they link to JSON Lines, CSV or TSV files, those are saved instead of the page text. Obeys robots.txt.
Scrape scrape_site(const std::string &url, int max_pages, const std::string &dir, const WebFetch &fetch,
                   const std::atomic<bool> *cancel = nullptr, int delay_ms = 1000);

// Saves up to `max_files` EPUB books into `dir`, from direct download links or the EPUB links on pages.
// Scrape::data_files counts the books.
Scrape scrape_epubs(const std::vector<std::string> &urls, int max_files, const std::string &dir, const WebFetch &fetch,
                    const std::atomic<bool> *cancel = nullptr, int delay_ms = 1000);

// The https address a link on the page `base` points to, or "".
std::string resolve_link(const std::string &base, std::string href);
bool robots_allows(const std::string &robots, const std::string &path);

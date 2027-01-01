// Finds stories on a website and saves each story's readable text, or the data files the pages link to.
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
  int pages = 0, data_files = 0;  // pages is the number of stories saved
  int skipped = 0;                // landing pages whose story text could not be reached
};
// Title and readable story text from an HTML page, with tags, scripts, styles and page chrome removed.
std::string story_text(const std::string &html);
// A file name made from a story title.
std::string story_filename(const std::string &title);

// Finds up to `max_stories` stories on the same site and section as `url` and saves each as its own text file.
// Listing pages and story summary pages are only used to find the real story text. Multi-page stories are combined.
// When pages link to JSON Lines, CSV or TSV files, those are saved instead. Obeys robots.txt.
// `saved` is updated with the number of stories written so far.
Scrape scrape_site(const std::string &url, int max_stories, const std::string &dir, const WebFetch &fetch,
                   const std::atomic<bool> *cancel = nullptr, int delay_ms = 1000, std::atomic<int> *saved = nullptr);

// Saves up to `max_files` EPUB books into `dir`, from direct download links or the EPUB links on pages.
// Scrape::data_files counts the books.
Scrape scrape_epubs(const std::vector<std::string> &urls, int max_files, const std::string &dir, const WebFetch &fetch,
                    const std::atomic<bool> *cancel = nullptr, int delay_ms = 1000, std::atomic<int> *saved = nullptr);

// The https address a link on the page `base` points to, or "".
std::string resolve_link(const std::string &base, std::string href);
bool robots_allows(const std::string &robots, const std::string &path);

// Mixes a new seconds-per-item sample into the running pace. `pace_s` is negative before the first sample.
double scrape_pace(double pace_s, double sample_s);
// Progress such as "Saved 4 of 20 stories, about 3 min left". `noun` is "stories" or "books".
std::string scrape_progress(int done, int target, double pace_s, const char *noun);
// A finished duration such as "45 s" or "2 min 10 s".
std::string scrape_took(double seconds);

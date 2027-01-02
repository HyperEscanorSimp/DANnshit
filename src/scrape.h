// Finds stories on a website and saves each story's readable text, or the data files the pages link to.
#pragma once
#include <atomic>
#include <functional>
#include <string>
#include <vector>

struct WebPage {
  std::string body, url, type;  // url is where redirects ended up
  int status = 0;               // HTTP status, or 0 when the fetch did not report one
  int retry_after = 0;          // seconds from Retry-After, or 0
};
// Downloads one https URL of at most `limit` bytes.
using WebFetch = std::function<bool(const std::string &url, size_t limit, WebPage &page)>;
// `part` is where a download is kept until it has been read.
WebFetch curl_fetch(std::atomic<int> *pid, const std::string &part);

struct Scrape {
  std::string error;
  int pages = 0, data_files = 0;  // pages is the number of stories saved
  int skipped = 0;                // landing pages whose story text could not be reached
  int duplicates = 0;             // stories already saved for this custom AI
  bool stopped = false;
};
// Title and readable story text from an HTML page, with tags, scripts, styles and page chrome removed.
std::string story_text(const std::string &html);
// A file name made from a story title.
std::string story_filename(const std::string &title);
// Canonical key for a story URL. AO3 chapter, full-work, adult-gate, query and fragment links share one work key.
std::string story_key(const std::string &url);
// Hidden index file kept in a scrape dataset. Training skips names that start with '.'.
inline constexpr const char *kScrapeIndex = ".scrape-index";

// One saved story: identity, file name and content hash.
struct StoryRecord {
  std::string key, file, hash, url;
};
// Stories already saved, used to skip duplicates across runs.
struct StoryIndex {
  std::vector<StoryRecord> stories;
  bool has_key(const std::string &key) const;
  bool has_hash(const std::string &hash) const;
  void add(StoryRecord rec);
};
// Loads indexes from dataset folders. Missing index files are rebuilt from story file names and hashes.
void load_story_indexes(const std::vector<std::string> &dirs, StoryIndex &index);
void save_story_index(const std::string &dir, const StoryIndex &index);

// Finds stories on the same site and section as `url` and saves each as its own text file.
// `max_stories` <= 0 keeps going until the site runs out or `cancel` is set. Listing pages and story summary
// pages are only used to find the real story text. Multi-page stories are combined.
// When pages link to JSON Lines, CSV or TSV files, those are saved instead. Obeys robots.txt.
// Stories already in `known` or in `dir`'s index are skipped, preferably before they are fetched.
// `saved` and `duplicates` are updated as the run proceeds.
Scrape scrape_site(const std::string &url, int max_stories, const std::string &dir, const WebFetch &fetch,
                   const std::atomic<bool> *cancel = nullptr, int delay_ms = 1000, std::atomic<int> *saved = nullptr,
                   const StoryIndex *known = nullptr, std::atomic<int> *duplicates = nullptr);

// Saves up to `max_files` EPUB books into `dir`, from direct download links or the EPUB links on pages.
// Scrape::data_files counts the books.
Scrape scrape_epubs(const std::vector<std::string> &urls, int max_files, const std::string &dir, const WebFetch &fetch,
                    const std::atomic<bool> *cancel = nullptr, int delay_ms = 1000);

// The https address a link on the page `base` points to, or "".
std::string resolve_link(const std::string &base, std::string href);
bool robots_allows(const std::string &robots, const std::string &path);

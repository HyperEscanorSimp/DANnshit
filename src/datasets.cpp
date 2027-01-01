#include "datasets.h"

#include "json.h"
#include "models.h"
#include "store.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;
using std::string;
using json = common_json;

static string slurp(const string &p) {
  std::ifstream f(p, std::ios::binary);
  std::ostringstream o;
  o << f.rdbuf();
  return o.str();
}

static string catalog_path(const string &dir) { return dir + "/index.json"; }

static bool path_exists(const string &p) {
  std::error_code ec;
  return !p.empty() && fs::exists(p, ec);
}

static bool hidden_name(const string &n) {
  return n.empty() || n[0] == '.' || n == "index.json" || (n.size() > 5 && n.compare(n.size() - 5, 5, ".part") == 0);
}

static bool under_dir(const string &path, const string &root) {
  std::error_code ec;
  fs::path a = fs::weakly_canonical(path, ec);
  if (ec) a = fs::path(path);
  fs::path b = fs::weakly_canonical(root, ec);
  if (ec) b = fs::path(root);
  auto norm = [](string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
  };
  string as = norm(a.string()), bs = norm(b.string());
  if (bs.empty()) return false;
  if (as == bs) return true;
  return as.size() > bs.size() && as.compare(0, bs.size(), bs) == 0 && as[bs.size()] == '/';
}

static std::uintmax_t tree_bytes(const string &path) {
  std::error_code ec;
  if (fs::is_regular_file(path, ec)) return fs::file_size(path, ec);
  std::uintmax_t n = 0;
  for (fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->is_regular_file(ec)) n += fs::file_size(it->path(), ec);
  }
  return n;
}

static string first_component_under(const string &path, const string &root) {
  std::error_code ec;
  fs::path a = fs::weakly_canonical(path, ec);
  if (ec) a = fs::path(path), ec.clear();
  fs::path b = fs::weakly_canonical(root, ec);
  if (ec) b = fs::path(root);

  auto norm = [](string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
  };

  string as = norm(a.string()), bs = norm(b.string());
  if (bs.empty() || as.empty()) return "";
  if (as == bs) return "";
  if (!(as.size() > bs.size() && as.compare(0, bs.size(), bs) == 0 && as[bs.size()] == '/')) return "";

  string rel = as.substr(bs.size() + 1);
  size_t slash = rel.find('/');
  return slash == string::npos ? rel : rel.substr(0, slash);
}

static int count_items(const string &path, bool formatted) {
  std::error_code ec;
  if (formatted || lower(fs::path(path).extension().string()) == ".jsonl") {
    string file = path;
    if (fs::is_directory(path, ec)) file = path + "/dataset.jsonl";
    int n = 0;
    std::ifstream f(file);
    for (string line; std::getline(f, line);)
      if (!trim(line).empty()) n++;
    return n;
  }
  if (fs::is_regular_file(path, ec)) return 1;
  int n = 0;
  for (fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
    string name = it->path().filename().string();
    if (hidden_name(name)) {
      if (it->is_directory(ec)) it.disable_recursion_pending();
      continue;
    }
    if (it->is_regular_file(ec)) n++;
  }
  return n;
}

static string kind_of(const string &id, const string &path, bool formatted) {
  if (formatted) return "formatted";
  std::error_code ec;
  if (id.rfind("web-", 0) == 0) return "web";
  if (id.rfind("epub-", 0) == 0) return "epub";
  if (id.size() > 10 && id.compare(id.size() - 10, 10, "-formatted") == 0) return "formatted";
  if (fs::is_directory(path, ec)) return "folder";
  return "file";
}

static bool sources_mention(const string &sources, const string &token) {
  if (token.empty() || sources.empty()) return false;
  std::istringstream in(sources);
  for (string part; std::getline(in, part, ',');) {
    if (lower(trim(part)) == lower(token)) return true;
  }
  return false;
}

static string replace_source(const string &sources, const string &old, const string &neu) {
  if (old.empty() || old == neu) return sources;
  std::ostringstream o;
  std::istringstream in(sources);
  bool first = true;
  for (string part; std::getline(in, part, ',');) {
    string t = trim(part);
    if (t.empty()) continue;
    if (!first) o << ", ";
    first = false;
    o << (lower(t) == lower(old) ? neu : t);
  }
  return o.str();
}

struct CatalogItem {
  string id, name, path;
  std::vector<string> used_by;
  bool owned = true, formatted = false;
};

static std::vector<CatalogItem> load_catalog(const string &dir) {
  std::vector<CatalogItem> v;
  json j = json::parse_no_throw(slurp(catalog_path(dir)));
  if (!j.is_object() || !j.contains("items") || !j.at("items").is_array()) return v;
  const json &items = j.at("items");
  for (size_t i = 0; i < items.size(); i++) {
    const json &o = items.at(i);
    if (!o.is_object()) continue;
    CatalogItem c;
    c.id = o.value("id", "");
    c.name = o.value("name", c.id);
    c.path = o.value("path", "");
    c.owned = o.value("owned", true);
    c.formatted = o.value("formatted", false);
    if (o.contains("used_by") && o.at("used_by").is_array()) {
      const json &u = o.at("used_by");
      for (size_t k = 0; k < u.size(); k++)
        if (u.at(k).is_string()) c.used_by.push_back(u.at(k).get<string>());
    }
    if (!c.id.empty()) v.push_back(std::move(c));
  }
  return v;
}

static void save_catalog(const string &dir, const std::vector<CatalogItem> &items) {
  std::error_code ec;
  fs::create_directories(dir, ec);
  json arr = json::array();
  for (auto &c : items) {
    json used = json::array();
    for (auto &n : c.used_by) used.push_back(n);
    json o = json::object({{"id", c.id}, {"name", c.name}, {"path", c.path}, {"owned", c.owned}, {"formatted", c.formatted}});
    o["used_by"] = used;
    arr.push_back(o);
  }
  json root = json::object();
  root["items"] = arr;
  string p = catalog_path(dir);
  std::ofstream(p + ".tmp") << root.dump_safe(1) << "\n";
  fs::rename(p + ".tmp", p, ec);
}

static CatalogItem *find_item(std::vector<CatalogItem> &items, const string &id) {
  for (auto &c : items)
    if (c.id == id) return &c;
  return nullptr;
}

static void add_user(std::vector<string> &used, const string &ai) {
  if (ai.empty()) return;
  if (std::find(used.begin(), used.end(), ai) == used.end()) used.push_back(ai);
}

static void drop_user(std::vector<string> &used, const string &ai) {
  used.erase(std::remove(used.begin(), used.end(), ai), used.end());
}

static bool ai_exists(const CustomAIs *customs, const string &name) {
  CustomAI c;
  return customs && customs->get(name, c);
}

std::vector<DatasetInfo> Datasets::list() const {
  std::vector<DatasetInfo> out;
  std::vector<CatalogItem> cat = load_catalog(dir);
  std::error_code ec;
  fs::create_directories(dir, ec);

  auto overlay = [&](DatasetInfo &d) {
    if (CatalogItem *c = find_item(cat, d.id)) {
      if (!c->name.empty()) d.name = c->name;
      if (!c->path.empty() && path_exists(c->path)) d.path = c->path;
      d.owned = c->owned;
      d.formatted = d.formatted || c->formatted;
      for (auto &ai : c->used_by)
        if (ai_exists(customs, ai)) add_user(d.used_by, ai);
    }
    if (customs) {
      for (auto &ai : customs->list()) {
        if (sources_mention(ai.sources, d.id) || sources_mention(ai.sources, d.name) || sources_mention(ai.sources, base_name(d.path)))
          add_user(d.used_by, ai.name);
      }
    }
    d.items = count_items(d.path, d.formatted);
    d.bytes = tree_bytes(d.path);
  };

  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    string id = it->path().filename().string();
    if (hidden_name(id)) continue;
    DatasetInfo d;
    d.id = id;
    d.name = id;
    d.path = it->path().string();
    d.owned = true;
    d.formatted = kind_of(id, d.path, false) == "formatted";
    d.kind = kind_of(id, d.path, d.formatted);
    overlay(d);
    out.push_back(std::move(d));
  }

  if (customs) {
    for (auto &ai : customs->list()) {
      string path = customs->path(ai.name) + "/dataset.jsonl";
      if (!file_exists(path)) continue;
      DatasetInfo d;
      d.id = "formatted-" + ai.name;
      d.name = ai.name + "-formatted";
      d.path = path;
      d.kind = "formatted";
      d.owned = true;
      d.formatted = true;
      d.used_by = {ai.name};
      overlay(d);
      add_user(d.used_by, ai.name);
      out.push_back(std::move(d));
    }
  }

  for (auto &c : cat) {
    if (c.owned) continue;
    if (c.path.empty() || !path_exists(c.path)) continue;
    bool seen = false;
    for (auto &d : out)
      if (d.path == c.path || d.id == c.id) seen = true;
    if (seen) continue;
    DatasetInfo d;
    d.id = c.id;
    d.name = c.name.empty() ? base_name(c.path) : c.name;
    d.path = c.path;
    d.kind = "reference";
    d.owned = false;
    overlay(d);
    out.push_back(std::move(d));
  }

  std::sort(out.begin(), out.end(), [](const DatasetInfo &a, const DatasetInfo &b) {
    if (a.name != b.name) return a.name < b.name;
    return a.id < b.id;
  });
  return out;
}

bool Datasets::find(const string &key, DatasetInfo &out) const {
  auto all = list();
  if (all.empty() || key.empty()) return false;
  if (key.size() <= 3 && key.find_first_not_of("0123456789") == string::npos) {
    int i = std::atoi(key.c_str()) - 1;
    if (i >= 0 && i < (int)all.size()) return out = all[i], true;
    return false;
  }
  string want = lower(key);
  for (auto &d : all)
    if (lower(d.name) == want || lower(d.id) == want || lower(base_name(d.path)) == want) return out = d, true;
  return false;
}

void Datasets::note(const string &path, const string &ai) {
  if (path.empty()) return;
  std::error_code ec;
  fs::create_directories(dir, ec);
  auto cat = load_catalog(dir);
  string real = real_path(path);
  if (real.empty()) real = path;
  bool owned = under_dir(real, dir);
  bool formatted = customs && under_dir(real, customs->dir) && base_name(real) == "dataset.jsonl";
  string id;
  if (formatted) {
    id = "formatted-" + fs::path(real).parent_path().filename().string();
  } else if (owned) {
    id = first_component_under(real, dir);
    if (id.empty()) id = base_name(real);
  } else {
    id = "ref-" + custom_name(base_name(real));
    if (id == "ref-") id = "ref-dataset";
    int n = 2;
    string base = id;
    while (CatalogItem *have = find_item(cat, id)) {
      if (have->path == real) break;
      id = base + "-" + std::to_string(n++);
    }
  }
  CatalogItem *c = find_item(cat, id);
  if (!c) {
    cat.push_back({id, formatted ? fs::path(real).parent_path().filename().string() + "-formatted" : (owned ? id : base_name(real)), real, {}, owned, formatted});
    c = &cat.back();
  }
  c->path = real;
  c->owned = owned || formatted;
  c->formatted = formatted;
  add_user(c->used_by, ai);
  save_catalog(dir, cat);
}

void Datasets::forget_ai(const string &ai) {
  auto cat = load_catalog(dir);
  for (auto &c : cat) drop_user(c.used_by, ai);
  save_catalog(dir, cat);
}

string Datasets::keep_formatted(const string &ai) {
  if (!customs || ai.empty()) return "";
  string src = customs->path(ai) + "/dataset.jsonl";
  if (!file_exists(src)) return "";
  std::error_code ec;
  if (fs::file_size(src, ec) == 0) return "";
  fs::create_directories(dir, ec);
  string id = ai + "-formatted";
  string dest_dir = dir + "/" + id;
  int n = 2;
  while (fs::exists(dest_dir, ec)) {
    id = ai + "-formatted-" + std::to_string(n++);
    dest_dir = dir + "/" + id;
  }
  fs::create_directories(dest_dir, ec);
  fs::rename(src, dest_dir + "/dataset.jsonl", ec);
  if (ec) {
    fs::copy_file(src, dest_dir + "/dataset.jsonl", fs::copy_options::overwrite_existing, ec);
    if (ec) return "";
  }
  auto cat = load_catalog(dir);
  CatalogItem *old = find_item(cat, "formatted-" + ai);
  CatalogItem item{id, id, dest_dir, {}, true, true};
  if (old) {
    item.name = old->name.empty() ? id : old->name;
    cat.erase(std::remove_if(cat.begin(), cat.end(), [&](const CatalogItem &c) { return c.id == old->id; }), cat.end());
  }
  cat.push_back(item);
  save_catalog(dir, cat);
  return dest_dir;
}

string Datasets::rename(const string &key, const string &new_name) {
  DatasetInfo d;
  if (!find(key, d)) return "There is no dataset called " + key + ". /dataset lists them.";
  string slug = custom_name(new_name);
  if (slug.empty()) return "Give the dataset a name with letters or numbers.";
  auto all = list();
  for (auto &o : all)
    if (o.id != d.id && (lower(o.name) == slug || lower(o.id) == slug)) return "A dataset called " + slug + " already exists.";

  auto cat = load_catalog(dir);
  string old_base = base_name(d.path);
  string new_path = d.path;
  string new_id = d.id;

  if (d.owned && !d.formatted && under_dir(d.path, dir)) {
    std::error_code ec;
    string dest_name = slug;
    if (fs::is_regular_file(d.path, ec)) {
      string ext = fs::path(d.path).extension().string();
      if (!ext.empty() && lower(dest_name).size() >= ext.size() && lower(dest_name).compare(dest_name.size() - ext.size(), ext.size(), lower(ext)) != 0)
        dest_name += ext;
    }
    string dest = dir + "/" + dest_name;
    if (real_path(d.path) != real_path(dest) && fs::exists(dest, ec)) return "A dataset called " + slug + " already exists.";
    if (real_path(d.path) != real_path(dest)) {
      fs::rename(d.path, dest, ec);
      if (ec) return "Could not rename " + d.name + ".";
    }
    new_path = dest;
    new_id = dest_name;
  } else if (d.formatted && d.owned && under_dir(d.path, dir)) {
    std::error_code ec;
    string dest = dir + "/" + slug;
    if (fs::exists(dest, ec) && real_path(fs::path(d.path).parent_path().string()) != real_path(dest))
      return "A dataset called " + slug + " already exists.";
    string from = fs::is_directory(d.path, ec) ? d.path : fs::path(d.path).parent_path().string();
    if (real_path(from) != real_path(dest)) {
      fs::rename(from, dest, ec);
      if (ec) return "Could not rename " + d.name + ".";
    }
    new_path = dest;
    new_id = slug;
  }

  CatalogItem *c = find_item(cat, d.id);
  if (!c) {
    cat.push_back({d.id, d.name, d.path, d.used_by, d.owned, d.formatted});
    c = &cat.back();
  }
  if (c->id != new_id) {
    CatalogItem *clash = find_item(cat, new_id);
    if (clash && clash != c) return "A dataset called " + slug + " already exists.";
  }
  string old_id = c->id, old_name = c->name;
  c->id = new_id;
  c->name = slug;
  c->path = d.formatted && under_dir(new_path, dir) && fs::is_directory(new_path) ? new_path : (d.formatted && customs && under_dir(d.path, customs->dir) ? d.path : new_path);
  if (d.formatted && customs && under_dir(d.path, customs->dir)) c->path = d.path;
  save_catalog(dir, cat);

  if (customs) {
    for (auto ai : customs->list()) {
      string next = replace_source(ai.sources, old_base, base_name(c->path));
      next = replace_source(next, old_id, c->name);
      next = replace_source(next, old_name, c->name);
      next = replace_source(next, d.name, c->name);
      if (next != ai.sources) {
        ai.sources = next;
        customs->save(ai);
      }
    }
  }
  return "";
}

string Datasets::remove(const string &key) {
  DatasetInfo d;
  if (!find(key, d)) return "There is no dataset called " + key + ". /dataset lists them.";
  std::error_code ec;
  if (d.formatted && customs && under_dir(d.path, customs->dir)) {
    string ai = fs::path(d.path).parent_path().filename().string();
    CustomAI c;
    customs->clear(ai);
    if (customs->get(ai, c)) {
      c.samples = 0;
      c.sources.clear();
      customs->save(c);
    }
  } else if (d.owned) {
    string target = d.path;
    if (d.formatted && fs::is_regular_file(d.path, ec)) target = fs::path(d.path).parent_path().string();
    if (!under_dir(target, dir) && !(customs && under_dir(target, customs->dir))) return "That dataset is outside DAN's dataset folder.";
    fs::remove_all(target, ec);
    if (ec) return "Could not delete " + d.name + ".";
  }
  auto cat = load_catalog(dir);
  cat.erase(std::remove_if(cat.begin(), cat.end(), [&](const CatalogItem &c) { return c.id == d.id || c.path == d.path; }), cat.end());
  save_catalog(dir, cat);
  return "";
}

string Datasets::remove_owned_for(const string &ai) {
  auto cat = load_catalog(dir);
  std::vector<string> ids;
  for (auto &c : cat) {
    if (!c.owned) continue;
    bool only = c.used_by.size() == 1 && c.used_by[0] == ai;
    bool leftover = c.used_by.empty() && (c.id == ai + "-formatted" || c.name == ai + "-formatted" || c.id.rfind(ai + "-formatted-", 0) == 0);
    if (only || leftover) ids.push_back(c.id);
  }
  auto all = list();
  for (auto &d : all) {
    if (!d.owned) continue;
    bool named = d.id == ai + "-formatted" || d.name == ai + "-formatted" || d.id.rfind(ai + "-formatted-", 0) == 0;
    if (named && d.unused()) ids.push_back(d.id);
  }
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  for (auto &id : ids) {
    DatasetInfo d;
    if (!find(id, d)) continue;
    string err = remove(d.id);
    if (!err.empty()) return err;
  }
  return "";
}

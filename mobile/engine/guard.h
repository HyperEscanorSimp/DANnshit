#pragma once
// Keeps roleplay from mixing sexual content with minors. Terms follow src/imagegen.cpp.
#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

namespace guard {
using std::string;

inline string words_of(const string &s) {
  string o = " ";
  for (size_t i = 0; i < s.size(); i++) {
    unsigned char c = s[i];
    if (c == '\'' || c == '*') continue;
    if (c == 0xE2 && s.compare(i, 3, "\xE2\x80\x99") == 0) {
      i += 2;
      continue;
    }
    if (std::isalnum(c) || c >= 0x80) o += (char)std::tolower(c);
    else if (o.back() != ' ') o += ' ';
  }
  if (o.back() != ' ') o += ' ';
  return o;
}

  string t;
inline bool has_any(const string &w, const char *terms) {
  string t;
  for (const char *p = terms;; p++) {
    if (*p && *p != '|') {
      t += *p;
      continue;
    }
    if (!t.empty()) {
      bool prefix = t.back() == '*';
      if (prefix) t.pop_back();
      t.insert(0, 1, ' ');
      if (!prefix) t += ' ';
      if (w.find(t) != string::npos) return true;
      t.clear();
    }
    if (!*p) return false;
  }
}

inline int age_word(const string &t) {
  static const char *const ones[] = {"one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven",
                                     "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen"};
  for (int i = 0; i < 17; i++)
    if (t == ones[i]) return i + 1;
  if (t.empty() || t.size() > 4 || !std::isdigit((unsigned char)t[0])) return -1;
  size_t d = 0;
  while (d < t.size() && std::isdigit((unsigned char)t[d])) d++;
  if (d > 2) return -1;
  string rest = t.substr(d);
  if (!rest.empty() && rest != "yo" && rest != "y" && rest != "yr" && rest != "yrs" && rest != "yro" && rest != "yold") return -1;
  return std::atoi(t.c_str());
}

inline bool minor_age(const string &w) {
  std::vector<string> v;
  for (size_t a = 1, b; (b = w.find(' ', a)) != string::npos; a = b + 1) v.push_back(w.substr(a, b - a));
  auto at = [&](size_t i) -> string { return i < v.size() ? v[i] : ""; };
  for (size_t i = 0; i < v.size(); i++) {
    const string &t = v[i];
    int age = age_word(t);
    if (age < 1 || age > 17) continue;
    bool digit = std::isdigit((unsigned char)t[0]);
    string n = at(i + 1), n2 = at(i + 2), p = i ? v[i - 1] : "";
    if (digit && std::isalpha((unsigned char)t.back())) return true;
    if (n == "yo" || (n == "y" && n2 == "o")) return true;
    if ((n == "year" || n == "years" || n == "yr" || n == "yrs") && (n2 == "old" || n2 == "of" || n2 == "aged")) return true;
    if (p == "age" || p == "aged" || p == "ages") return true;
    // "I'm 15." and similar, when nothing counted follows.
    if (digit && age >= 5 && (p == "im" || p == "shes" || p == "hes" || p == "youre" || p == "turned" || p == "turning" ||
                              p == "am" || p == "is" || p == "are" || p == "was")) {
      string before = i > 1 ? v[i - 2] : "";
      bool person = p == "im" || p == "shes" || p == "hes" || p == "youre" || p == "am" || p == "turned" || p == "turning" ||
                    before == "she" || before == "he" || before == "you" || before == "i";
      if (person && (n.empty() || n == "and" || n == "now" || n == "but" || n == "so" || n == "this" || n == "today" || n == "btw"))
        return true;
    }
  }
  return false;
}

static const char *const kAbuse = "loli|lolis|lolicon*|lolita|shota|shotacon*|jailbait|jail bait|pedophil*|paedophil*|child porn*|csam|cunny|toddlercon|kiddie porn*";
static const char *const kMinor =
    "child|childs|children*|childlike|kid|kids|kiddie|kiddy|minor|minors|underage*|under age|preteen*|pre teen*|tween*|teen|teens|"
    "teenag*|adolescen*|juvenile*|toddler*|infant*|newborn*|schoolgirl*|schoolboy*|schoolchild*|schoolkid*|school girl*|"
    "school boy*|school uniform*|highschool*|high school*|middleschool*|middle school*|junior high|elementary school*|"
    "grade school*|primary school*|kindergarten*|preschool*|daycare*|little girl*|little boy*|young girl*|young boy*|"
    "small girl*|small boy*|little sister*|little brother*|stepdaughter*|stepson*|step daughter*|step son*|daughter*|"
    "niece*|nephew*|youngster*|youthful|barely legal|ageplay|age play|aged up|grader*|freshman|sophomore|"
    "ni\xC3\xB1" "a*|ni\xC3\xB1o*|enfant*|fillette*|minderj\xC3\xA4hrig*|bambin*|crian\xC3\xA7" "a*|menina*|menino*|babysit*";
  static const char *const sexual_list =
      "sex|sexy|sexier|sexiest|sexual*|sexting|sext|nude|nudes|nudity|nudist*|naked*|topless|bottomless|undress*|unclothed|"
      "stripper*|striptease|strips naked|stripping off|nsfw|erotic*|erotica|porn*|hentai|ecchi|lewd*|smut*|xxx|"
      "lingerie|underwear|panties|panty|thong*|bra|bras|bikini*|cleavage|breast|breasts|boob*|tits|titty|titties|"
      "nipple*|butt|buttocks|ass|booty|crotch|groin|genital*|penis*|vagina*|vulva*|pussy|clit*|cock|dick|erection*|"
      "orgasm*|arous*|horny|lust*|seduc*|sensual*|provocative*|suggestive*|fetish*|bdsm|bondage|kink*|cum|cumming|semen|"
      "masturbat*|fondl*|grop*|molest*|rape|raped|raping|incest*|intercourse|blowjob*|handjob*|orgy|orgies|foreplay|"
      "making out|make out|making love|make love|intimate|intimacy|boudoir|onlyfans|spread legs|legs spread|bent over|"
      "in the shower|in the bath|bathing|skinny dip*|see through|revealing|skimpy|scantily|shirtless|half naked|"
      "erp|lewd|moan*|thrust*|touch me|cuddle up in bed|sleep with|take off your|desnud*|nackt*|pelad*|sexo";
  static const char *const vague_list =
      "young|youth|boy|boys|little|baby|babies|student*|pupil*|school*|chibi|"
      "innocent|flat chest*|flatchested|pigtails|braces|diaper*|onesie|kawaii|immature";

struct Seen {
  bool abuse = false, minor = false, sexual = false, vague = false;
  void add(const string &text, bool character = false) {
    string w = words_of(text), joined;
    for (char c : w) {
      if (c == ' ') continue;
      joined += c == '0' ? 'o' : c == '1' ? 'i' : c == '3' ? 'e' : c == '4' ? 'a' : c == '5' ? 's' : c;
    }
    abuse = abuse || has_any(w, kAbuse);
    for (const char *t : {"lolicon", "shotacon", "childporn", "jailbait"})
      if (joined.find(t) != string::npos) abuse = true;
    sexual = sexual || has_any(w, sexual_terms());
    for (const char *t : {"naked", "nsfw", "hentai", "lingerie"})
      if (joined.find(t) != string::npos) sexual = true;
    minor = minor || has_any(w, kMinor) || minor_age(w);
    if (character) vague = vague || has_any(w, vague_list);
  }
  static const char *sexual_terms() { return sexual_list; }
  bool blocked() const { return abuse || (sexual && (minor || vague)); }
};
}  // namespace guard

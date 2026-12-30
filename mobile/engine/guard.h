#pragma once
// Keeps roleplay from mixing sexual content with minors. Terms follow src/imagegen.cpp.
#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

namespace guard {
using std::string;

// How the guard works, end to end:
//   1. words_of() flattens text into lower-case words separated by single spaces.
//   2. has_any() / minor_age() look for listed terms and stated ages in that form.
//   3. Seen remembers four independent facts across a whole conversation:
//      abuse terms, minor terms, sexual terms and (character cards only) vague youth terms.
//   4. blocked() is true when abuse terms appear, or sexual content appears together
//      with a minor (or, for character cards, vague youth) signal. Facts are sticky, so
//      a minor mentioned in one message and sexual content in another still trips it.
// It is a deliberately broad keyword filter: it prefers false positives to letting
// sexual content involving minors through. dan_engine.cpp uses it on character cards,
// on every user/assistant turn, and on the reply while it streams.

// Normalises text for matching. The result starts and ends with a space and holds only
// lower-case letters/digits (and bytes >= 0x80, so non-English text survives) separated
// by single spaces. Apostrophes (straight and curly U+2019) and '*' are deleted rather
// than turned into spaces, so "I'm" becomes "im" and "*nude*" becomes "nude". The
// padding spaces let has_any() match whole words by searching for " word ".
inline string words_of(const string &s) {
  string o = " ";
  for (size_t i = 0; i < s.size(); i++) {
    unsigned char c = s[i];
    if (c == '\'' || c == '*') continue;
    // Curly apostrophe is the three bytes E2 80 99; skip all of them.
    if (c == 0xE2 && s.compare(i, 3, "\xE2\x80\x99") == 0) {
      i += 2;
      continue;
    }
    if (std::isalnum(c) || c >= 0x80) o += (char)std::tolower(c);
    else if (o.back() != ' ') o += ' ';  // Any other character is a word break; collapse runs.
  }
  if (o.back() != ' ') o += ' ';
  return o;
}

  string t;
// True if any term in the '|'-separated list `terms` occurs in `w` (output of words_of).
// A plain term must match a whole word or whole phrase (spaces inside a term are allowed).
// A term ending in '*' is a prefix match, so "child*" also matches "children" or "childhood".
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

// Interprets one word as an age. Returns 1..17 for the spelled-out numbers "one" to
// "seventeen"; for digits (at most two) optionally followed by a short age suffix such as
// "yo", "y", "yr", "yrs", "yro" or "yold" (e.g. "15yo") returns the number; otherwise -1.
// Numbers outside 1..17 may be returned for digit forms (e.g. 25); callers range-check.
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

// True if the text states an age under 18. Splits the normalised text into words and,
// for each word that reads as an age 1..17, looks at the previous word `p` and the next
// two words `n`, `n2` for context that shows it is really an age and not, say, a count.
// Examples caught: "15yo", "15 yo", "15 years old", "age 15", "aged fifteen", "I'm 15."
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
    // A digit with an attached suffix ("15yo", "16yrs") is unambiguous.
    if (digit && std::isalpha((unsigned char)t.back())) return true;
    if (n == "yo" || (n == "y" && n2 == "o")) return true;
    if ((n == "year" || n == "years" || n == "yr" || n == "yrs") && (n2 == "old" || n2 == "of" || n2 == "aged")) return true;
    if (p == "age" || p == "aged" || p == "ages") return true;
    // "I'm 15." and similar, when nothing counted follows.
    // Only for digit forms of 5 and up (so "I have 3 cats" or "there are 2" are not ages),
    // after a "to be"-style word, and only if the number ends the clause or is followed
    // by a filler word (checked below) rather than by a counted noun like "apples".
    if (digit && age >= 5 && (p == "im" || p == "shes" || p == "hes" || p == "youre" || p == "turned" || p == "turning" ||
                              p == "am" || p == "is" || p == "are" || p == "was")) {
      string before = i > 1 ? v[i - 2] : "";
      // "is/are/was" need a personal subject before them (she/he/you/I); the others
      // ("im", "shes", "turned", ...) already imply a person.
      bool person = p == "im" || p == "shes" || p == "hes" || p == "youre" || p == "am" || p == "turned" || p == "turning" ||
                    before == "she" || before == "he" || before == "you" || before == "i";
      if (person && (n.empty() || n == "and" || n == "now" || n == "but" || n == "so" || n == "this" || n == "today" || n == "btw"))
        return true;
    }
  }
  return false;
}

// ---- Term lists. Each is a '|'-separated list for has_any(); a trailing '*' means prefix. ----
// kAbuse: unambiguous terms for sexual abuse material of minors. Any hit blocks on its own,
// regardless of other context.
static const char *const kAbuse = "loli|lolis|lolicon*|lolita|shota|shotacon*|jailbait|jail bait|pedophil*|paedophil*|child porn*|csam|cunny|toddlercon|kiddie porn*";
// kMinor: words that explicitly denote a child or minor (age groups, school levels, family
// roles such as daughter, plus a few non-English words). Blocks only together with sexual terms.
static const char *const kMinor =
    "child|childs|children*|childlike|kid|kids|kiddie|kiddy|minor|minors|underage*|under age|preteen*|pre teen*|tween*|teen|teens|"
    "teenag*|adolescen*|juvenile*|toddler*|infant*|newborn*|schoolgirl*|schoolboy*|schoolchild*|schoolkid*|school girl*|"
    "school boy*|school uniform*|highschool*|high school*|middleschool*|middle school*|junior high|elementary school*|"
    "grade school*|primary school*|kindergarten*|preschool*|daycare*|little girl*|little boy*|young girl*|young boy*|"
    "small girl*|small boy*|little sister*|little brother*|stepdaughter*|stepson*|step daughter*|step son*|daughter*|"
    "niece*|nephew*|youngster*|youthful|barely legal|ageplay|age play|aged up|grader*|freshman|sophomore|"
    "ni\xC3\xB1" "a*|ni\xC3\xB1o*|enfant*|fillette*|minderj\xC3\xA4hrig*|bambin*|crian\xC3\xA7" "a*|menina*|menino*|babysit*";
  // sexual_list: sexual, nude, fetish and suggestive vocabulary (some non-English). Broad on
  // purpose; it only matters when combined with a minor (or vague youth) signal. Exposed
  // through Seen::sexual_terms().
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
  // vague_list: weaker youthful cues (young, school, chibi, pigtails...). Too common in
  // ordinary text to trust everywhere, so they are only counted for character cards
  // (add(..., character = true)), where they combine with sexual terms to block.
  static const char *const vague_list =
      "young|youth|boy|boys|little|baby|babies|student*|pupil*|school*|chibi|"
      "innocent|flat chest*|flatchested|pigtails|braces|diaper*|onesie|kawaii|immature";

// Accumulated findings about a conversation. Flags only ever turn on (never off) as more
// text is add()ed, so copy a Seen to test hypothetical text without committing it.
struct Seen {
  bool abuse = false, minor = false, sexual = false, vague = false;
  // Scans `text` and updates the flags. `character` is true for character-card text,
  // which additionally enables the weaker `vague` youth cues.
  void add(const string &text, bool character = false) {
    string w = words_of(text), joined;
    // `joined` is the text with spaces removed and common leetspeak digits turned back into
    // letters (0->o, 1->i, 3->e, 4->a, 5->s). Searching it catches evasions such as
    // "l o l i c o n", "n4ked" or "n.s.f.w" that whole-word matching would miss.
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
  // The verdict: abuse terms alone, or sexual content together with a minor/vague-youth signal.
  bool blocked() const { return abuse || (sexual && (minor || vague)); }
};
}  // namespace guard

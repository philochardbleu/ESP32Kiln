#include <stdio.h>
#include <string.h>
#include <string>
#include "../ESP32Kiln_profile.h"

static int failed = 0, checks = 0;
#define CHECK(x) do { checks++; if (!(x)) { failed++; printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

static PROFILE_CHECK check(const std::string &s) { return profile_check(s.data(), s.size(), 1200, 40); }
static PROFILE_ERROR err(const std::string &s) { return check(s).error; }
static std::string copy(const char *s, size_t size) { char d[100]; utf8_copy(d, s, size); return d; }

int main() {
  // Good files
  CHECK(err("# Biscuit\n95:30:20\n600:100:30\n") == PROFILE_OK);
  CHECK(check("# Biscuit\n95:30:20\n600:100:30").steps == 2);
  CHECK(err("# Émail, cuisson à 1200 °C : œuvre d'été ~ [n°1] €\r\n\r\n 95:30:20 # montée très lente\r\n") == PROFILE_OK);
  CHECK(err("\t95:0:0\t# tab\n") == PROFILE_OK); CHECK(err("1200:9999:9999") == PROFILE_OK);

  // Steps
  CHECK(err("1201:10:10") == PROFILE_TOO_HOT); CHECK(err("600:10") == PROFILE_BAD_STEP);
  CHECK(err("600:10:10:10") == PROFILE_BAD_STEP); CHECK(err("600::10") == PROFILE_BAD_STEP);
  CHECK(err(":10:10") == PROFILE_BAD_STEP); CHECK(err("600:10:") == PROFILE_BAD_STEP);
  CHECK(err("620.5:180:120") == PROFILE_BAD_STEP); CHECK(err("-5:10:10") == PROFILE_BAD_STEP);
  CHECK(err("600:65546:1") == PROFILE_BAD_STEP); CHECK(err("600:1é:1") == PROFILE_BAD_STEP);
  CHECK(err("600: 10:10") == PROFILE_BAD_STEP); CHECK(err("::::::::::::::") == PROFILE_BAD_STEP);
  CHECK(err("1111:1111:11111") == PROFILE_LONG_LINE);
  CHECK(check("# a\n\n95:30:20\n600:x:30\n95:1:1").line == 4);

  // Whole file
  std::string many;
  for (int a = 0; a < 40; a++) many += "100:1:1\n";
  CHECK(err(many) == PROFILE_OK); CHECK(err(many + "# end\n") == PROFILE_OK);
  CHECK(err(many + "100:1:1\n") == PROFILE_TOO_MANY); CHECK(check(many + "100:1:1\n").line == 41);
  CHECK(err("") == PROFILE_EMPTY); CHECK(err("# only text\n") == PROFILE_EMPTY);

  // Text: Windows encoding, cut or overlong characters, control characters
  CHECK(err("# caf\xE9\n95:30:20") == PROFILE_BAD_TEXT); CHECK(err("95:30:20 # \xC3") == PROFILE_BAD_TEXT);
  CHECK(err("# \xC0\xAF\n95:1:1") == PROFILE_BAD_TEXT); CHECK(err("# \xED\xA0\x80\n95:1:1") == PROFILE_BAD_TEXT);
  CHECK(err(std::string("# a\0b\n95:1:1", 12)) == PROFILE_BAD_TEXT); CHECK(err("# \x1B[0m\n95:1:1") == PROFILE_BAD_TEXT);

  // Copies with a limited size
  CHECK(copy("été", 100) == "été"); CHECK(copy("été", 6) == "été"); CHECK(copy("été", 5) == "ét"); CHECK(copy("été", 2) == "");
  CHECK(copy("caf\xE9!", 100) == "caf?!"); CHECK(copy("a\tb", 100) == "a b"); CHECK(copy("", 1) == "");

  printf("%d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}

// What a shader container answered, remembered (common/dxc.hpp): ContainsName and Dxc's reflection questions give
// the answers a fresh search and a fresh parse give, from memory the second time; what has no digest of its own is
// remembered nothing; one Dxc::Scope shares one parse among a container's questions; and what KeepAnswers keeps in
// its file is read by a later start (as the next game start would), the file's end cut off, a byte changed, another
// version and a folder that cannot be written included.
//   shader_memory_test [DXCOMPILER_FOLDER CONTAINERS_FOLDER]
// Without arguments the name search alone, on containers made here. With them also every reflection question on the
// game's shader containers found under the folder (shader_*.bin, *_vs.bin, *_ps.bin: RayTracing's captures), with what
// a pipeline's questions cost afresh and remembered.
// SPDX-License-Identifier: MIT
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "common/background.hpp"
#include "common/dxc.hpp"

namespace {

using Bytes = std::vector<uint8_t>;

uint32_t Next(uint32_t* state) {  // xorshift32
  *state ^= *state << 13;
  *state ^= *state >> 17;
  *state ^= *state << 5;
  return *state;
}

// A container of `payload` random bytes with a digest of its own (no two calls give the same).
Bytes Container(size_t payload, uint32_t* state) {
  static uint32_t serial = 0;
  Bytes c(32 + payload);
  memcpy(c.data(), "DXBC", 4);
  const uint32_t digest[4] = {++serial, 0x9E3779B9u * serial, ~serial, 0x51ED270Bu};
  memcpy(c.data() + 4, digest, sizeof(digest));
  const uint32_t size = static_cast<uint32_t>(c.size());
  memcpy(c.data() + 24, &size, sizeof(size));
  for (size_t i = 32; i < c.size(); ++i) c[i] = static_cast<uint8_t>(Next(state));
  return c;
}

// Writes `name` as LLVM bitcode does: fields of `wide` bits from bit `bit` of the buffer on, the least significant
// first; 8 bits a character of a resource's name, 6 (a to z, A to Z, 0 to 9, '.', '_') of a function's.
void Embed(Bytes* c, size_t bit, std::string_view name, int wide = 8) {
  for (size_t k = 0; k < name.size(); ++k) {
    const char ch = name[k];
    const int six = ch >= 'a' && ch <= 'z'   ? ch - 'a'
                    : ch >= 'A' && ch <= 'Z' ? ch - 'A' + 26
                    : ch >= '0' && ch <= '9' ? ch - '0' + 52
                    : ch == '.'              ? 62
                                             : 63;
    const int value = wide == 6 ? six : ch;
    for (int j = 0; j < wide; ++j) {
      const size_t at = bit + static_cast<size_t>(wide) * k + static_cast<size_t>(j);
      const uint8_t mask = static_cast<uint8_t>(1u << (at % 8));
      if ((value >> j & 1) != 0) (*c)[at / 8] |= mask;
      else (*c)[at / 8] &= static_cast<uint8_t>(~mask);
    }
  }
}

Bytes ReadFile(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

double MsSince(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

constexpr uint32_t kUntouched = 0xDEADBEEFu;

// Every reflection question of one container, its answers as words: a 1 or a 0, then the outputs (kUntouched where
// the question left them alone).
std::vector<uint32_t> AskAll(const ff7r::Dxc& dxc, const Bytes& c) {
  std::vector<uint32_t> out;
  const auto info_words = [&](const ff7r::ResourceInfo* infos, size_t n) {
    for (size_t i = 0; i < n; ++i)
      out.insert(out.end(), {infos[i].binding.reg, infos[i].binding.space, infos[i].type, infos[i].dimension,
                             infos[i].return_type, infos[i].stride, infos[i].count});
  };
  const auto fresh_infos = [](ff7r::ResourceInfo* infos, size_t n) {
    for (size_t i = 0; i < n; ++i)
      infos[i] = {{kUntouched, kUntouched}, kUntouched, kUntouched, kUntouched, kUntouched, kUntouched};
  };
  const char* const sets[][3] = {{"View", nullptr, nullptr},
                                 {"BoneMatrices", "View", "Primitive"},
                                 {"View_PrimitiveSceneData", "View", nullptr},
                                 {"NoSuchResource", nullptr, nullptr},
                                 {"View", "NoSuchResource", nullptr}};
  for (const auto& set : sets) {
    size_t n = 0;
    while (n < 3 && set[n] != nullptr) ++n;
    ff7r::ResourceInfo infos[3];
    fresh_infos(infos, 3);
    out.push_back(dxc.DescribeResources(c.data(), c.size(), set, n, infos) ? 1 : 0);
    info_words(infos, n);
  }
  {
    ff7r::ResourceInfo info;
    fresh_infos(&info, 1);
    out.push_back(dxc.DescribeResource(c.data(), c.size(), "View", &info) ? 1 : 0);
    info_words(&info, 1);
  }
  {
    ff7r::Binding a = {kUntouched, kUntouched}, b = {kUntouched, kUntouched};
    out.push_back(dxc.FindPair(c.data(), c.size(), "BoneMatrices", "PreviousBoneMatrices", &a, &b) ? 1 : 0);
    out.insert(out.end(), {a.reg, a.space, b.reg, b.space});
  }
  const char* const members[][3] = {{"View_PreViewTranslation", "View_StateFrameIndex", nullptr},
                                    {"View_TemporalAAJitter", "View_TranslatedWorldToView", "View_ViewToClipNoAA"},
                                    {"View_PreViewTranslation", "View_NoSuchMember", nullptr}};
  for (const auto& set : members) {
    size_t n = 0;
    while (n < 3 && set[n] != nullptr) ++n;
    ff7r::Binding binding = {kUntouched, kUntouched};
    uint32_t offsets[3] = {kUntouched, kUntouched, kUntouched};
    out.push_back(dxc.FindConstants(c.data(), c.size(), "View", set, n, &binding, offsets) ? 1 : 0);
    out.insert(out.end(), {binding.reg, binding.space, offsets[0], offsets[1], offsets[2]});
  }
  {
    uint32_t group[3] = {kUntouched, kUntouched, kUntouched};
    out.push_back(dxc.ThreadGroupSize(c.data(), c.size(), group) ? 1 : 0);
    out.insert(out.end(), {group[0], group[1], group[2]});
  }
  return out;
}
constexpr uint64_t kQuestions = 11;  // AskAll's

// Dxc::FindInText's reader: at how many places a shader discards; none for one that keeps every pixel.
bool DiscardsIn(const std::string& text, uint32_t* count) {
  uint32_t found = 0;
  for (size_t at = 0; (at = text.find("call void @dx.op.discard", at)) != std::string::npos; ++at) ++found;
  if (found != 0) *count = found;
  return found != 0;
}

}  // namespace

int main(int argc, char** argv) {
  int failures = 0;
  const auto check = [&](bool ok, const std::string& what) {
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
    failures += ok ? 0 : 1;
  };
  uint32_t state = 0x2545F491u;

  // --- The search itself: a name at every bit shift, at the container's start, middle and very end ----------------
  {
    const std::string name = "SceneTexturesStruct_ScreenSpaceAOTexture";
    bool found_all = true, absent_all = true, cut_all = true;
    for (int shift = 0; shift < 8; ++shift) {
      for (int place = 0; place < 3; ++place) {
        Bytes c = Container(4096, &state);
        // The last place a whole name fits: its last bit is the container's last but (8 - shift) % 8.
        const size_t last_bit = (c.size() - name.size()) * 8 - (shift != 0 ? 8 : 0) + shift;
        const size_t bit = place == 0 ? 32 * 8 + shift : place == 1 ? 2000 * 8 + shift : last_bit;
        absent_all = absent_all && !ff7r::SearchName(c.data(), c.size(), name);
        Embed(&c, bit, name);
        found_all = found_all && ff7r::SearchName(c.data(), c.size(), name);
        if (place == 2) {  // a byte shorter, the name's end is cut off
          c.pop_back();
          cut_all = cut_all && !ff7r::SearchName(c.data(), c.size(), name);
        }
      }
    }
    check(found_all, "the search finds a name at each of the eight bit shifts, at a container's start, middle and end");
    check(absent_all, "it finds none in random bytes");
    check(cut_all, "nor a name whose last character the container's end cuts off");
    Bytes c = Container(64, &state);
    check(!ff7r::SearchName(c.data(), c.size(), "V") && !ff7r::SearchName(c.data(), c.size(), std::string(200, 'x')),
          "a name of one character or longer than the container: not found");
  }
  {
    const std::string name = "dx.op.discard";  // 78 bits
    bool found_all = true, absent_all = true, cut_all = true, apart = true;
    for (int shift = 0; shift < 8; ++shift) {
      for (int place = 0; place < 3; ++place) {
        Bytes c = Container(4096, &state);
        // The last place: the last bit of that shift from which the whole name fits.
        const size_t room = c.size() * 8 - 6 * name.size();
        const size_t bit = place == 0   ? 32 * 8 + shift
                           : place == 1 ? 2000 * 8 + shift
                                        : room - (room % 8 + 8 - static_cast<size_t>(shift)) % 8;
        absent_all = absent_all && !ff7r::SearchFunction(c.data(), c.size(), name);
        Embed(&c, bit, name, 6);
        found_all = found_all && ff7r::SearchFunction(c.data(), c.size(), name);
        apart = apart && !ff7r::ContainsName(c.data(), c.size(), name) &&
                ff7r::ContainsFunction(c.data(), c.size(), name) && !ff7r::ContainsName(c.data(), c.size(), name);
        if (place == 2) {
          c.pop_back();
          cut_all = cut_all && !ff7r::SearchFunction(c.data(), c.size(), name);
        }
      }
    }
    Bytes wide = Container(4096, &state);
    Embed(&wide, 700 * 8 + 3, name);
    check(found_all && absent_all && cut_all,
          "a function's name in 6-bit characters: found at each of the eight bit shifts, at a container's start, "
          "middle and end; none in random bytes, nor one cut off");
    check(apart && !ff7r::SearchFunction(wide.data(), wide.size(), name) &&
              !ff7r::SearchFunction(wide.data(), wide.size(), "no name of six bits"),
          "and it is a question of its own: a resource's name answers for no function, nor the other way round");
  }

  // --- ContainsName: the search's answers, the second time from memory ------------------------------------------
  std::vector<std::string> names;
  for (int i = 0; i < 80; ++i)
    names.push_back("Material_Texture2D_" + std::to_string(i) + (i % 3 == 0 ? "Sampler" : ""));
  std::vector<Bytes> containers;
  std::vector<std::vector<bool>> expected;
  for (int k = 0; k < 16; ++k) {
    Bytes c = Container(3000 + 97 * k, &state);
    for (int i = 0; i < 80; ++i)
      if ((Next(&state) & 3) == 0) Embed(&c, (40 + (Next(&state) % 2800)) * 8 + Next(&state) % 8, names[i]);
    std::vector<bool> has;
    for (int i = 0; i < 80; ++i) has.push_back(ff7r::SearchName(c.data(), c.size(), names[i]));
    containers.push_back(std::move(c));
    expected.push_back(std::move(has));
  }
  {
    size_t held = 0;
    for (const auto& has : expected)
      for (bool h : has) held += h ? 1 : 0;
    check(held > 150 && held < 16 * 80 - 150, "the containers made here hold some of the names and lack others");
    // 64 names first, then 16 more (before session 112 only the first 64 were remembered).
    const auto round = [&](int first, int last, uint64_t* searched, uint64_t* remembered) {
      const ff7r::NameStats before = ff7r::ContainsNameStats();
      bool same = true;
      for (size_t k = 0; k < containers.size(); ++k)
        for (int i = first; i < last; ++i)
          same = same && ff7r::ContainsName(containers[k].data(), containers[k].size(), names[i]) == expected[k][i];
      const ff7r::NameStats after = ff7r::ContainsNameStats();
      *searched = after.searches - before.searches;
      *remembered = after.remembered - before.remembered;
      return same;
    };
    uint64_t searched = 0, remembered = 0;
    check(round(0, 64, &searched, &remembered) && searched == 16 * 64 && remembered == 0,
          "ContainsName, 64 names of 16 containers asked first: the search's answers, each searched");
    check(round(0, 64, &searched, &remembered) && searched == 0 && remembered == 16 * 64,
          "asked again: the same answers, all from memory");
    // The same bytes at another address are the same container.
    {
      const Bytes copy = containers[5];
      const ff7r::NameStats before = ff7r::ContainsNameStats();
      bool same = true;
      for (int i = 0; i < 64; ++i)
        same = same && ff7r::ContainsName(copy.data(), copy.size(), names[i]) == expected[5][i];
      check(same && ff7r::ContainsNameStats().searches == before.searches,
            "a copy of a container at another address: from memory too");
    }
    bool right = round(64, 80, &searched, &remembered);
    const uint64_t first_searched = searched;
    right = round(64, 80, &searched, &remembered) && right;
    check(right && first_searched == 16 * 16 && searched == 0 && remembered == 16 * 16,
          "names past the first 64: right answers, remembered as well");
    // Threads asking at once.
    std::vector<std::thread> threads;
    std::vector<int> wrong(8, 0);
    for (int t = 0; t < 8; ++t)
      threads.emplace_back([&, t] {
        uint32_t s = 0x1234567u + 977u * static_cast<uint32_t>(t);
        for (int n = 0; n < 4000; ++n) {
          const size_t k = Next(&s) % containers.size();
          const int i = static_cast<int>(Next(&s) % 80);
          if (ff7r::ContainsName(containers[k].data(), containers[k].size(), names[i]) != expected[k][i]) ++wrong[t];
        }
      });
    for (std::thread& t : threads) t.join();
    int wrong_all = 0;
    for (int w : wrong) wrong_all += w;
    check(wrong_all == 0, "eight threads asking 4000 times each at once: every answer right");
  }
  {
    // What is no whole container with a digest is remembered nothing.
    const std::string name = "LightAttenuationTexture";
    Bytes zero = Container(2000, &state), other_size = Container(2000, &state), no_magic = Container(2000, &state);
    Embed(&zero, 900 * 8 + 3, name);
    memset(zero.data() + 4, 0, 16);
    // The digests Direct3D 12 can be set up to take in place of one (ones, twos): every such container has them, so
    // two different ones, one with the name and one without, must not answer for each other.
    Bytes ones_with = Container(2000, &state), ones_without = Container(2000, &state), nearly = Container(2000, &state);
    Embed(&ones_with, 700 * 8 + 5, name);
    memset(ones_with.data() + 4, 1, 16);
    memset(ones_without.data() + 4, 1, 16);
    memset(nearly.data() + 4, 2, 16);
    nearly[19] = 3;  // one byte off: a digest like any other
    other_size.push_back(0);
    no_magic[0] = 'X';
    uint64_t digest[2];
    const ff7r::NameStats before = ff7r::ContainsNameStats();
    bool right = true;
    for (int pass = 0; pass < 2; ++pass) {
      right = right && ff7r::ContainsName(zero.data(), zero.size(), name);
      right = right && !ff7r::ContainsName(other_size.data(), other_size.size(), name);
      right = right && !ff7r::ContainsName(no_magic.data(), no_magic.size(), name);
      right = right && ff7r::ContainsName(ones_with.data(), ones_with.size(), name);
      right = right && !ff7r::ContainsName(ones_without.data(), ones_without.size(), name);
    }
    const ff7r::NameStats after = ff7r::ContainsNameStats();
    check(right && after.searches - before.searches == 10 && after.remembered == before.remembered &&
              !ff7r::ContainerDigest(zero.data(), zero.size(), digest) &&
              !ff7r::ContainerDigest(ones_with.data(), ones_with.size(), digest) &&
              ff7r::ContainerDigest(nearly.data(), nearly.size(), digest) &&
              !ff7r::ContainerDigest(other_size.data(), other_size.size(), digest) &&
              !ff7r::ContainerDigest(no_magic.data(), no_magic.size(), digest) &&
              !ff7r::ContainerDigest(zero.data(), 16, digest) &&
              ff7r::ContainerDigest(containers[0].data(), containers[0].size(), digest),
          "a digest of zeros or of one byte repeated, another size than the header's, no \"DXBC\": no digest, "
          "searched each time");
    // With the memory off nothing is remembered, and what was is dropped.
    ff7r::Dxc::Remember(false);
    const ff7r::NameStats off_before = ff7r::ContainsNameStats();
    bool off_right = true;
    for (int pass = 0; pass < 2; ++pass)
      off_right =
          off_right && ff7r::ContainsName(containers[0].data(), containers[0].size(), names[0]) == expected[0][0];
    const ff7r::NameStats off_after = ff7r::ContainsNameStats();
    ff7r::Dxc::Remember(true);
    const bool again = ff7r::ContainsName(containers[0].data(), containers[0].size(), names[0]) == expected[0][0];
    const ff7r::NameStats on_after = ff7r::ContainsNameStats();
    check(off_right && again && off_after.searches - off_before.searches == 2 &&
              on_after.searches - off_after.searches == 1,
          "with the memory off every question is searched, and turned on again it starts empty");
  }

  // --- Kept from one game start to the next (KeepAnswers) ----------------------------------------------------------
  {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path folder = fs::temp_directory_path() / "ff7r_shader_memory_test";
    fs::remove_all(folder, ec);
    const fs::path file = folder / "cache" / "shader-answers.bin";
    const auto start_game = [&](const fs::path& where) {  // the memory empty, the file read
      ff7r::Dxc::Remember(false);
      ff7r::Dxc::Remember(true);
      return ff7r::KeepAnswers(where);
    };
    const size_t all = containers.size() * 80;
    const auto ask_all = [&](uint64_t* searched) {  // every name of every container: the search's answers?
      const ff7r::NameStats before = ff7r::ContainsNameStats();
      bool same = true;
      for (size_t k = 0; k < containers.size(); ++k)
        for (int i = 0; i < 80; ++i)
          same = same && ff7r::ContainsName(containers[k].data(), containers[k].size(), names[i]) == expected[k][i];
      *searched = ff7r::ContainsNameStats().searches - before.searches;
      return same;
    };
    const auto bytes_of = [&]() { return ReadFile(file); };
    const auto batches_of = [](const Bytes& b) {  // each batch's place and count of records
      std::vector<std::pair<size_t, uint32_t>> out;
      for (size_t at = 16; at + 16 <= b.size();) {
        uint32_t length = 0, count = 0;
        memcpy(&length, b.data() + at, 4);
        memcpy(&count, b.data() + at + 4, 4);
        out.emplace_back(at, count);
        at += 16 + length;
      }
      return out;
    };
    const auto write = [&](const Bytes& bytes) {
      std::ofstream(file, std::ios::binary | std::ios::trunc)
          .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    uint64_t searched = 0;
    // The first start, with the background thread running as in the game: every answer goes to the file, in batches.
    const std::string none = start_game(folder);
    const uint64_t written_before = ff7r::KeptAnswersStats().written;
    ff7r::Background().Start();
    bool right = ask_all(&searched);
    ff7r::Background().Flush();
    ff7r::Background().Stop();
    const uint64_t written = ff7r::KeptAnswersStats().written - written_before;
    const Bytes first = bytes_of();
    const size_t batch_bytes = first.size() - 16 - 28 * all;  // 16 a batch
    check(none.empty() && right && searched == all && written == all && first.size() > 16 + 28 * all &&
              batch_bytes % 16 == 0 && batch_bytes / 16 < all,
          "the first start: no file to read, every name searched, and each answer written to the file by the "
          "background thread, in " +
              std::to_string(batch_bytes / 16) + " batches");
    // The next start: all read, nothing searched or written.
    const std::string read = start_game(folder);
    right = ask_all(&searched);
    check(read.rfind("Shader answers: " + std::to_string(all) + " kept in ", 0) == 0 && right && searched == 0 &&
              bytes_of() == first,
          "the next start: every answer read and the same, none searched, the file unchanged: " + read);
    // The file's end cut off (the process ended in a write): the last batch's answers are asked again, and written in
    // its place.
    {
      const auto batches = batches_of(first);
      Bytes cut = first;
      cut.resize(cut.size() - 5);
      write(cut);
      const std::string note = start_game(folder);
      right = ask_all(&searched);
      const std::string again = start_game(folder);
      uint64_t searched_again = 0;
      const bool right_again = ask_all(&searched_again);
      check(note.find("were cut off or changed") != std::string::npos && right && searched == batches.back().second &&
                again.rfind("Shader answers: " + std::to_string(all) + " kept in ", 0) == 0 &&
                again.find("cut off") == std::string::npos && right_again && searched_again == 0,
            "its end cut off: the whole batches read, the " + std::to_string(searched) +
                " answers of the last asked again and written in its place; the start after reads them all");
    }
    // A byte changed in the first batch: it and every batch after it dropped, all asked again, the file rewritten.
    {
      Bytes changed = first;
      changed[16 + 16 + 28 * batches_of(first).front().second / 2] ^= 0x20;
      write(changed);
      const std::string note = start_game(folder);
      right = ask_all(&searched);
      const std::string again = start_game(folder);
      uint64_t searched_again = 0;
      const bool right_again = ask_all(&searched_again);
      check(note.rfind("Shader answers: 0 kept in ", 0) == 0 && note.find("cut off or changed") != std::string::npos &&
                right && searched == all && again.rfind("Shader answers: " + std::to_string(all) + " kept", 0) == 0 &&
                right_again && searched_again == 0,
            "a byte of its first batch changed: nothing of it read, every answer asked again and the file rewritten");
    }
    // Another version: written afresh.
    {
      Bytes other = first;
      other[8] = static_cast<uint8_t>(other[8] + 1);
      write(other);
      const std::string note = start_game(folder);
      right = ask_all(&searched);
      const Bytes rewritten = bytes_of();
      const std::string again = start_game(folder);
      check(note.find("no file of this version, so it is written afresh") != std::string::npos && right &&
                searched == all && rewritten.size() >= 16 && memcmp(rewritten.data(), first.data(), 16) == 0 &&
                again.rfind("Shader answers: " + std::to_string(all) + " kept", 0) == 0,
            "a file of another version: written afresh, from its header");
    }
    // A folder that cannot be written (its cache folder is a file): the answers right from memory, the writes given up
    // after 8 failures.
    {
      const fs::path blocked = folder / "blocked";
      fs::create_directories(blocked, ec);
      std::ofstream(blocked / "cache") << "not a folder";
      const uint64_t failed_before = ff7r::KeptAnswersStats().failed_writes;
      const std::string note = start_game(blocked);
      right = ask_all(&searched);
      uint64_t searched_again = 0;
      const bool right_again = ask_all(&searched_again);
      const uint64_t failed = ff7r::KeptAnswersStats().failed_writes - failed_before;
      check(note.empty() && right && searched == all && right_again && searched_again == 0 && failed == 8,
            "a folder that cannot be written: every answer right, from memory the second time, and the writes given "
            "up after " +
                std::to_string(failed) + " failures");
    }
    ff7r::Dxc::Remember(false);  // the file let go
    ff7r::Dxc::Remember(true);
    fs::remove_all(folder, ec);
  }

  // --- The reflection's questions on the game's containers --------------------------------------------------------
  if (argc >= 3) {
    ff7r::Dxc dxc;
    std::string error;
    const std::filesystem::path folders[1] = {argv[1]};
    if (!dxc.Initialize(folders, 1, &error)) {
      printf("FAIL  dxcompiler.dll: %s\n", error.c_str());
      return 1;
    }
    std::vector<Bytes> shaders;
    std::set<std::pair<uint64_t, uint64_t>> seen;
    for (const auto& e : std::filesystem::recursive_directory_iterator(argv[2])) {
      if (!e.is_regular_file() || e.path().extension() != ".bin") continue;
      const std::string file = e.path().filename().string();
      const auto ends = [&](const char* tail) {
        return file.size() >= strlen(tail) && file.compare(file.size() - strlen(tail), strlen(tail), tail) == 0;
      };
      if (file.rfind("shader_", 0) != 0 && !ends("_vs.bin") && !ends("_ps.bin")) continue;
      Bytes code = ReadFile(e.path());
      uint64_t digest[2];
      if (!ff7r::ContainerDigest(code.data(), code.size(), digest) || !seen.insert({digest[0], digest[1]}).second)
        continue;
      shaders.push_back(std::move(code));
    }
    check(shaders.size() >= 20, "the folder has " + std::to_string(shaders.size()) +
                                    " different shader containers of the game's, each with its digest");
    if (shaders.size() >= 20) {
      ff7r::Dxc::Remember(false);
      std::vector<std::vector<uint32_t>> fresh;
      const ff7r::Dxc::Stats s0 = ff7r::Dxc::stats();
      auto start = std::chrono::steady_clock::now();
      for (const Bytes& c : shaders) fresh.push_back(AskAll(dxc, c));
      const double fresh_ms = MsSince(start);
      const ff7r::Dxc::Stats s1 = ff7r::Dxc::stats();
      size_t yes = 0, no = 0, untouched_wrong = 0;
      for (const auto& words : fresh) {
        // AskAll's layout: after each answer its outputs; a no leaves them all untouched.
        const size_t outputs[kQuestions] = {7, 21, 14, 7, 14, 7, 4, 5, 5, 5, 3};
        size_t at = 0;
        for (size_t q = 0; q < kQuestions; ++q) {
          const bool ok = words[at++] != 0;
          (ok ? yes : no) += 1;
          if (!ok)
            for (size_t i = 0; i < outputs[q]; ++i) untouched_wrong += words[at + i] != kUntouched ? 1 : 0;
          at += outputs[q];
        }
      }
      check(s1.asked - s0.asked == kQuestions * shaders.size() &&
                s1.parses - s0.parses == kQuestions * shaders.size() && s1.remembered == s0.remembered,
            "with the memory off each of the " + std::to_string(kQuestions) + " questions a container parses it");
      check(yes > shaders.size() && no > shaders.size() && untouched_wrong == 0,
            "the questions have " + std::to_string(yes) + " answers yes and " + std::to_string(no) +
                " no, and a no writes nothing to its outputs");
      ff7r::Dxc::Remember(true);
      bool same_first = true, same_again = true;
      start = std::chrono::steady_clock::now();
      for (size_t i = 0; i < shaders.size(); ++i) same_first = same_first && AskAll(dxc, shaders[i]) == fresh[i];
      const double first_ms = MsSince(start);
      const ff7r::Dxc::Stats s2 = ff7r::Dxc::stats();
      start = std::chrono::steady_clock::now();
      for (size_t i = 0; i < shaders.size(); ++i) same_again = same_again && AskAll(dxc, shaders[i]) == fresh[i];
      const double again_ms = MsSince(start);
      const ff7r::Dxc::Stats s3 = ff7r::Dxc::stats();
      // DescribeResource("View") is DescribeResources' first set again: one question in memory.
      check(same_first && s2.parses - s1.parses == (kQuestions - 1) * shaders.size() &&
                s2.remembered - s1.remembered == shaders.size(),
            "with the memory on, asked first: the same answers, a parse each but the one question asked twice");
      check(same_again && s3.parses == s2.parses && s3.remembered - s2.remembered == kQuestions * shaders.size(),
            "asked again: the same answers, all from memory, nothing parsed");
      {
        const Bytes copy = shaders[0];
        const ff7r::Dxc::Stats before = ff7r::Dxc::stats();
        check(AskAll(dxc, copy) == fresh[0] && ff7r::Dxc::stats().parses == before.parses,
              "a copy of a container at another address: from memory too");
      }
      // One scope: a container's questions share one parse (the memory off, so that each would parse).
      ff7r::Dxc::Remember(false);
      bool shared_same = true;
      const ff7r::Dxc::Stats s4 = ff7r::Dxc::stats();
      const size_t scoped = shaders.size() < 40 ? shaders.size() : 40;
      for (size_t i = 0; i < scoped; ++i) {
        const ff7r::Dxc::Scope scope;
        const ff7r::Dxc::Scope inner;  // scopes nest: the outer one's end releases the parse
        shared_same = shared_same && AskAll(dxc, shaders[i]) == fresh[i];
      }
      const ff7r::Dxc::Stats s5 = ff7r::Dxc::stats();
      {
        // Two containers in turn under one scope: each change of container parses.
        const ff7r::Dxc::Scope scope;
        ff7r::ResourceInfo info;
        for (int n = 0; n < 3; ++n) {
          dxc.DescribeResource(shaders[0].data(), shaders[0].size(), "View", &info);
          dxc.DescribeResource(shaders[1].data(), shaders[1].size(), "View", &info);
        }
      }
      const ff7r::Dxc::Stats s6 = ff7r::Dxc::stats();
      ff7r::ResourceInfo info;
      dxc.DescribeResource(shaders[0].data(), shaders[0].size(), "View", &info);
      dxc.DescribeResource(shaders[0].data(), shaders[0].size(), "View", &info);
      const ff7r::Dxc::Stats s7 = ff7r::Dxc::stats();
      ff7r::Dxc::Remember(true);
      check(
          shared_same && s5.parses - s4.parses == scoped,
          "under a scope a container's " + std::to_string(kQuestions) + " questions share one parse, the same answers");
      check(s6.parses - s5.parses == 6 && s7.parses - s6.parses == 2,
            "a scope keeps one container's parse (two in turn parse each time), and none is kept past its end");
      const double parse_ms =
          static_cast<double>(s1.parse_ns - s0.parse_ns) / 1e6 / static_cast<double>(s1.parses - s0.parses);
      printf(
          "      (%zu containers: a parse %.3f ms on average; a container's %llu questions %.3f ms afresh, %.3f ms "
          "with the memory on first, %.4f ms remembered)\n",
          shaders.size(), parse_ms, static_cast<unsigned long long>(kQuestions), fresh_ms / shaders.size(),
          first_ms / shaders.size(), again_ms / shaders.size());
      // A number found in a shader's disassembled text: a parse the first time, then from memory by its question's
      // words, and from the file at a later start.
      {
        std::error_code ec;
        const std::filesystem::path folder = std::filesystem::temp_directory_path() / "ff7r_shader_memory_test_text";
        std::filesystem::remove_all(folder, ec);
        std::vector<uint32_t> right;
        for (size_t i = 0; i < scoped; ++i) {
          std::string text;
          uint32_t n = kUntouched;
          const bool read = dxc.Disassemble(shaders[i].data(), shaders[i].size(), &text, &error);
          right.push_back(read && DiscardsIn(text, &n) ? 1 : 0);
          right.push_back(n);
        }
        const auto ask = [&](const char* question, uint64_t* parses) {
          const uint64_t parsed = ff7r::Dxc::stats().parses;
          std::vector<uint32_t> answers;
          for (size_t i = 0; i < scoped; ++i) {
            uint32_t n = kUntouched;
            answers.push_back(dxc.FindInText(shaders[i].data(), shaders[i].size(), question, DiscardsIn, &n) ? 1 : 0);
            answers.push_back(n);
          }
          *parses = ff7r::Dxc::stats().parses - parsed;
          return answers == right;
        };
        uint64_t parses[4] = {};
        ff7r::KeepAnswers(folder);
        ff7r::Background().Start();
        const bool all_right = ask("its discards", parses) && ask("its discards", parses + 1) &&
                               ask("its discards, by another rule", parses + 2);
        ff7r::Background().Flush();
        ff7r::Background().Stop();
        ff7r::Dxc::Remember(false);
        ff7r::Dxc::Remember(true);
        ff7r::KeepAnswers(folder);
        const bool later_right = ask("its discards", parses + 3);
        size_t found = 0;
        for (size_t i = 0; i < right.size(); i += 2) found += right[i];
        check(all_right && parses[0] == scoped && parses[1] == 0 && parses[2] == scoped,
              "a number in a shader's text, " + std::to_string(found) + " of " + std::to_string(scoped) +
                  " have one: right, a parse each the first time and none the second, another question asked afresh");
        check(found > 0 && found < scoped && later_right && parses[3] == 0, "at a later start from the file");
        ff7r::Dxc::Remember(false);  // the file let go
        ff7r::Dxc::Remember(true);
        std::filesystem::remove_all(folder, ec);
      }
      // The names the add-ons ask at a pipeline's creation, searched and remembered.
      const char* const asked[] = {"LightAttenuationTexture",
                                   "SSRParams",
                                   "SceneTexturesStruct_ScreenSpaceAOTexture",
                                   "TranslucentBasePass_HZBTexture",
                                   "SubsurfaceInput0_Texture",
                                   "ShadowDepthPass",
                                   "BoneMatrices",
                                   "View_PrimitiveSceneData",
                                   "DrawRectangleParameters"};
      bool names_same = true;
      size_t held = 0;
      start = std::chrono::steady_clock::now();
      std::vector<bool> searched;
      for (const Bytes& c : shaders)
        for (const char* n : asked) searched.push_back(ff7r::SearchName(c.data(), c.size(), n));
      const double search_ms = MsSince(start);
      for (int pass = 0; pass < 2; ++pass) {
        size_t at = 0;
        start = std::chrono::steady_clock::now();
        for (const Bytes& c : shaders)
          for (const char* n : asked) {
            const bool has = ff7r::ContainsName(c.data(), c.size(), n);
            names_same = names_same && has == searched[at++];
            held += has && pass == 0 ? 1 : 0;
          }
      }
      const double remembered_ms = MsSince(start);
      check(names_same && held > 0,
            "the nine names a pipeline's creation asks, on every container: ContainsName as the search, " +
                std::to_string(held) + " held");
      printf("      (the nine names of a container: %.4f ms searched, %.5f ms remembered)\n",
             search_ms / shaders.size(), remembered_ms / shaders.size());
      // Kept from one start to the next: a later start's questions all answered from the file.
      {
        std::error_code ec;
        const std::filesystem::path folder = std::filesystem::temp_directory_path() / "ff7r_shader_memory_test_dxc";
        std::filesystem::remove_all(folder, ec);
        ff7r::Dxc::Remember(false);
        ff7r::Dxc::Remember(true);
        ff7r::KeepAnswers(folder);
        ff7r::Background().Start();
        for (const Bytes& c : shaders) AskAll(dxc, c);
        ff7r::Background().Flush();
        ff7r::Background().Stop();
        ff7r::Dxc::Remember(false);
        ff7r::Dxc::Remember(true);
        const std::string read = ff7r::KeepAnswers(folder);
        const ff7r::Dxc::Stats before = ff7r::Dxc::stats();
        bool same = true;
        for (size_t i = 0; i < shaders.size(); ++i) same = same && AskAll(dxc, shaders[i]) == fresh[i];
        const ff7r::Dxc::Stats after = ff7r::Dxc::stats();
        check(same && after.parses == before.parses &&
                  after.remembered - before.remembered == kQuestions * shaders.size(),
              "a later start: every question of every container answered from the file, the same answers, nothing "
              "parsed: " +
                  read);
        ff7r::Dxc::Remember(false);  // the file let go
        ff7r::Dxc::Remember(true);
        std::filesystem::remove_all(folder, ec);
      }
    }
  } else {
    printf("      (no dxcompiler folder and containers folder given: the reflection's questions not asked)\n");
  }
  printf("%s\n", failures == 0 ? "PASS" : "FAIL");
  return failures == 0 ? 0 : 1;
}

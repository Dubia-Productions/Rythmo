#include "rythmo/detx.hpp"
#include "rythmo/shot_detector.hpp"
#include "rythmo/srt.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#undef assert
#define assert(expression) do { if (!(expression)) { std::cerr << "Assertion failed at " << __FILE__ << ':' << __LINE__ << ": " << #expression << '\n'; std::abort(); } } while (false)

using namespace rythmo;

static const std::string sample = R"XML(<?xml version="1.0" encoding="UTF-8"?>
<detx copyright="Chinkel S.A.">
  <header><videofile timestamp="01:00:00:00">film.mov</videofile></header>
  <roles><role id="hero" name="Alex" gender="neutral" color="#123456" description="lead"><image>YWJj</image></role></roles>
  <body><rythmo fps="25">
    <loop timecode="00:00:00:00"/>
    <line role="hero" track="0" voice="on" type="normal">
      <lipsync timecode="00:00:01:00" type="in_open" link="on"/>
      <text>Bonjour<br/>à tous</text>
      <lipsync timecode="00:00:02:00" type="out_close" link="off"/>
    </line>
    <shot timecode="00:00:03:00"/>
    <vendor_extension keep="me"><nested>safe</nested></vendor_extension>
  </rythmo></body>
</detx>)XML";

int main() {
    const auto created = DetxDocument::create();
    assert(created.root().first_child("header") != nullptr);
    assert(created.root().first_child("header")->children().empty());

    const auto tc = Timecode::parse("01:02:03:12");
    assert(tc == Timecode::from_frames(tc.to_frames(25), 25));
    assert(tc.format() == "01:02:03:12");

    auto doc = DetxDocument::from_string(sample);
    assert(doc.fps() == 25 && !doc.fps_is_assumed());
    assert(doc.roles().size() == 1 && doc.lines().size() == 1 && doc.markers().size() == 2);
    assert(doc.lines()[0].text == "Bonjour\nà tous");
    assert(doc.lines()[0].text_segments.size() == 1);
    assert(doc.validate().empty());
    assert(doc.find_text("bonjour", std::nullopt, false, false).size() == 1);
    assert(doc.find_text("À TOUS", std::nullopt, false, false).size() == 1);
    assert(doc.find_text("jour", std::nullopt, true, false).empty());
    doc.set_lipsync_timecode(doc.lines()[0].lipsyncs[0], Timecode{0, 0, 1, 10});
    assert(doc.lines()[0].lipsyncs[0].timecode == (Timecode{0, 0, 1, 10}));

    const std::string segmented = R"XML(<detx><roles><role id="r" name="R"/></roles><body><rythmo fps="25">
      <line role="r" track="1">
        <lipsync timecode="00:00:01:00" type="in_open"/>
        <text>Bonjour</text>
        <lipsync timecode="00:00:01:12" type="mpb"/>
        <text>à tous</text>
        <lipsync timecode="00:00:02:00" type="out_open"/>
      </line>
    </rythmo></body></detx>)XML";
    auto segmented_doc = DetxDocument::from_string(segmented);
    auto& segmented_line = segmented_doc.lines()[0];
    assert(segmented_line.text == "Bonjour à tous");
    assert(segmented_line.text_segments.size() == 2);
    assert(segmented_line.text_segments[0].text == "Bonjour");
    assert(segmented_line.text_segments[0].text + segmented_line.text_segments[1].text == "Bonjourà tous");
    assert(segmented_line.text_segments[0].start == (Timecode{0, 0, 1, 0}));
    assert(segmented_line.text_segments[0].end == (Timecode{0, 0, 1, 12}));
    assert(segmented_line.text_segments[1].start == (Timecode{0, 0, 1, 12}));
    assert(segmented_line.text_segments[1].end == (Timecode{0, 0, 2, 0}));
    segmented_doc.set_line_text(segmented_line, "Salut tout le monde");
    assert(segmented_line.text == "Salut tout le monde");
    assert(segmented_line.text_segments.size() == 2);
    assert(segmented_line.text_segments[0].text + segmented_line.text_segments[1].text == segmented_line.text);
    assert(segmented_line.text_segments[0].end == (Timecode{0, 0, 1, 12}));
    const auto segmented_output = std::filesystem::current_path() / "rythmo_segment_test.detx";
    segmented_doc.save(segmented_output);
    const auto segmented_reread = DetxDocument::load(segmented_output);
    assert(segmented_reread.lines()[0].text == "Salut tout le monde");
    assert(segmented_reread.lines()[0].text_segments.size() == 2);
    assert(segmented_reread.lines()[0].text_segments[0].end == (Timecode{0, 0, 1, 12}));
    std::error_code segmented_ec;
    std::filesystem::remove(segmented_output, segmented_ec);

    const std::string whitespace_segments = R"XML(<detx><roles/><body><rythmo fps="25">
      <line track="0">
        <lipsync timecode="00:00:01:00" type="in_open"/><text>Bonjour</text>
        <lipsync timecode="00:00:01:10" type="mpb"/><text>  </text>
        <lipsync timecode="00:00:01:15" type="mpb"/><text>à tous</text>
        <lipsync timecode="00:00:02:00" type="out_open"/>
      </line>
    </rythmo></body></detx>)XML";
    const auto whitespace_doc = DetxDocument::from_string(whitespace_segments);
    assert(whitespace_doc.lines()[0].text == "Bonjour à tous");
    assert(whitespace_doc.lines()[0].text_segments.size() == 3);

    auto split_doc = DetxDocument::from_string(R"XML(<detx><roles/><body><rythmo fps="25">
      <line track="0"><lipsync timecode="00:00:01:00" type="in_open"/>
      <text>Bonjour à tous</text><lipsync timecode="00:00:02:00" type="out_open"/></line>
    </rythmo></body></detx>)XML");
    split_doc.split_line_at(split_doc.lines()[0], Timecode{0, 0, 1, 10});
    assert(split_doc.lines().size() == 1);
    assert(split_doc.lines()[0].text == "Bonjour à tous");
    assert(split_doc.lines()[0].text_segments.size() == 2);
    assert(split_doc.lines()[0].text_segments[0].end == (Timecode{0, 0, 1, 10}));
    assert(split_doc.lines()[0].text_segments[1].start == (Timecode{0, 0, 1, 10}));
    split_doc.set_lipsync_timecode(split_doc.lines()[0].lipsyncs.front(), Timecode{0, 0, 0, 20});
    assert(split_doc.lines()[0].text_segments[0].start == (Timecode{0, 0, 0, 20}));

    auto no_space_split = DetxDocument::from_string(R"XML(<detx><roles/><body><rythmo fps="25">
      <line track="0"><lipsync timecode="00:00:01:00" type="in_open"/>
      <text>AV1H265</text><lipsync timecode="00:00:02:00" type="out_open"/></line>
    </rythmo></body></detx>)XML");
    no_space_split.split_line_at(no_space_split.lines()[0], Timecode{0, 0, 1, 12});
    assert(no_space_split.lines()[0].text_segments.size() == 2);
    assert(no_space_split.lines()[0].text_segments[0].text == "AV1");
    assert(no_space_split.lines()[0].text_segments[1].text == "H265");
    assert(no_space_split.lines()[0].text_segments[0].text +
           no_space_split.lines()[0].text_segments[1].text == "AV1H265");

    auto shifted = DetxDocument::from_string(sample);
    shifted.shift_all_timecodes(25);
    assert(shifted.markers()[0].timecode == (Timecode{0, 0, 1, 0}));
    bool shift_rejected = false;
    try { shifted.shift_all_timecodes(-1000); } catch (const std::invalid_argument&) { shift_rejected = true; }
    assert(shift_rejected && shifted.markers()[0].timecode == (Timecode{0, 0, 1, 0}));

    auto editing = DetxDocument::from_string(sample);
    editing.set_video_reference("/media/source.mov");
    assert(editing.root().first_child("header")->first_child("videofile") != nullptr);
    editing.add_role("support", "Support", "#00AA55");
    editing.set_role_name("support", "Support Principal");
    editing.set_role_color("support", "#747DFF");
    assert(editing.roles().back().name == "Support Principal");
    assert(editing.roles().back().color == "#747DFF");
    const auto reloaded_roles = DetxDocument::from_string(editing.serialize());
    assert(reloaded_roles.roles().back().name == "Support Principal");
    assert(reloaded_roles.roles().back().color == "#747DFF");
    auto& added = editing.add_line("support", 2, Timecode{0, 0, 1, 12}, Timecode{0, 0, 2, 12});
    assert(editing.lines().size() == 2 && added.role_id == "support");
    bool used_role_rejected = false;
    try { editing.remove_role("support"); } catch (const std::invalid_argument&) { used_role_rejected = true; }
    assert(used_role_rejected && editing.roles().size() == 2);
    for (const auto& issue : editing.validate()) assert(issue.code != "body.events.unsorted");
    editing.remove_line(added);
    assert(editing.lines().size() == 1 && editing.roles().size() == 2);
    editing.remove_role("support");
    assert(editing.roles().size() == 1);

    auto role_source = DetxDocument::from_string(std::string(sample).replace(sample.find("name=\"Alex\""), 11, "name=\"Autre\""));
    const auto role_map = doc.import_roles(role_source);
    assert(role_map.size() == 1 && role_map[0].second == "hero_2");
    assert(doc.roles().size() == 2);

    auto nofps = sample;
    const auto fps_position = nofps.find(" fps=\"25\"");
    assert(fps_position != std::string::npos);
    nofps.erase(fps_position, std::string(" fps=\"25\"").size());
    auto missing_fps = DetxDocument::from_string(nofps);
    assert(missing_fps.fps_is_assumed());
    bool saw_fps_warning = false;
    for (const auto& issue : missing_fps.validate()) if (issue.code == "fps.assumed_default") saw_fps_warning = true;
    assert(saw_fps_warning);

    const std::string overlap = R"XML(<detx><roles><role id="r" name="R" color="#123456"/></roles><body><rythmo fps="25">
      <line role="r" track="3"><lipsync timecode="00:00:01:00"/><lipsync timecode="00:00:04:00"/></line>
      <line role="r" track="2"><lipsync timecode="00:00:03:00"/><lipsync timecode="00:00:03:12"/></line>
    </rythmo></body></detx>)XML";
    auto overlap_doc = DetxDocument::from_string(overlap);
    for (const auto& issue : overlap_doc.validate()) assert(issue.code != "body.events.unsorted");

    const std::string unordered_signs = R"XML(<detx><roles><role id="r" name="R" color="#123456"/></roles><body><line role="r" track="0">
      <lipsync timecode="00:00:02:00"/><lipsync timecode="00:00:01:00"/></line></body></detx>)XML";
    auto unordered_doc = DetxDocument::from_string(unordered_signs);
    bool saw_line_order = false;
    for (const auto& issue : unordered_doc.validate()) if (issue.code == "line.events.unsorted") saw_line_order = true;
    assert(saw_line_order);

    auto edited = DetxDocument::from_string(sample);
    edited.set_line_text(edited.lines()[0], "Salut\nle monde");
    const auto output = std::filesystem::current_path() / "rythmo_test.detx";
    edited.save(output);
    auto reread = DetxDocument::load(output);
    assert(reread.lines()[0].text == "Salut\nle monde");
    assert(reread.root().first_child("body") != nullptr);
    std::ifstream saved(output, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(saved)), {});
    assert(bytes.find("vendor_extension") != std::string::npos);
    std::error_code ec; std::filesystem::remove(output, ec);

    const std::string hostile = "<!DOCTYPE detx [<!ENTITY x SYSTEM 'file:///etc/passwd'>]><detx><roles/><body/></detx>";
    bool rejected = false;
    try { (void)DetxDocument::from_string(hostile); } catch (const DetxFormatError&) { rejected = true; }
    assert(rejected);

    std::string too_deep = "<detx>";
    for (int i = 0; i < 257; ++i) too_deep += "<x>";
    for (int i = 0; i < 257; ++i) too_deep += "</x>";
    too_deep += "</detx>";
    rejected = false;
    try { (void)DetxDocument::from_string(too_deep); } catch (const DetxFormatError&) { rejected = true; }
    assert(rejected);

    // SRT parser, Windows-1252 decoding, tag cleaning, overlap clamping & Piste 1 batch import
    const std::string raw_srt =
        "\xEF\xBB\xBF"
        "1\r\n"
        "00:00:01,000 --> 00:00:03,200\r\n"
        "<i>{\\an8}Hello &amp; welcome</i>\r\n"
        "to <font color=\"#ffffff\">Nod-Kraï!</font>\r\n"
        "\r\n"
        "2\r\n"
        "00:00:03,120 --> 00:00:05,000\r\n"
        "- Watch out!\r\n";
    const auto parsed_cues = parse_srt(raw_srt);
    assert(parsed_cues.size() == 2);
    assert(parsed_cues[0].start_ms == 1000 && parsed_cues[0].end_ms == 3200);
    assert(parsed_cues[0].text == "Hello & welcome to Nod-Kraï!");
    assert(parsed_cues[1].text == "Watch out!");

    // Windows-1252 French byte sequence ("C\x92est l\x9Cuvre") -> UTF-8 "C’est l’œuvre"
    const std::string cp1252_srt = "1\n00:00:02,000 --> 00:00:04,000\nC\x92" "est l\x92\x9C" "uvre.\n";
    const auto cp1252_cues = parse_srt(cp1252_srt);
    assert(cp1252_cues.size() == 1);
    assert(cp1252_cues[0].text == "C’est l’œuvre.");

    // Broadcast 01:00:00:00 offset auto-detection & Track 0 (Piste 1) non-overlapping conversion
    const Timecode smpte_hour{1, 0, 0, 0};
    assert(!srt_uses_embedded_video_start(parsed_cues, smpte_hour, 25));
    auto sync_specs = srt_cues_to_sync_lines(parsed_cues, "hero", 0, 25, smpte_hour);
    assert(sync_specs.size() == 2);
    assert(sync_specs[0].segments.front().start.format() == "01:00:01:00");
    // Cue 1 originally ended at 3.20s (frame 80), clamped cleanly to Cue 2's start at 3.12s (frame 78)
    assert(sync_specs[0].segments.back().end.format() == "01:00:03:03");
    assert(sync_specs[1].segments.front().start.format() == "01:00:03:03");

    // Multi-segment internal articulation batch insert & validation
    auto batch_doc = DetxDocument::create(25);
    batch_doc.add_role("en_voice", "Voix EN", "#60A5FA");
    SyncLineSpec articulated;
    articulated.role_id = "en_voice";
    articulated.track = 0;
    articulated.segments.push_back({"First clause, ", Timecode{0, 0, 2, 0}, Timecode{0, 0, 3, 5}});
    articulated.segments.push_back({"second clause.", Timecode{0, 0, 3, 5}, Timecode{0, 0, 4, 20}});
    assert(batch_doc.add_lines_batch({articulated}, true, 0) == 1);
    assert(batch_doc.lines().size() == 1);
    assert(batch_doc.lines()[0].text_segments.size() == 2);
    assert(batch_doc.lines()[0].lipsyncs.size() == 3);
    assert(batch_doc.add_shot_markers_batch({Timecode{0, 0, 1, 10}, Timecode{0, 0, 5, 0}}, true) == 2);
    assert(batch_doc.validate().empty());

    // ShotCutAnalyzer: detects real scene cuts while rejecting transient 2-frame flashes
    ShotCutAnalyzer detector(25, ShotSensitivity::Studio, Timecode{0, 0, 0, 0});
    std::vector<std::uint8_t> scene_a(ShotCutAnalyzer::kFrameBytes, 32);
    std::vector<std::uint8_t> flash_frame(ShotCutAnalyzer::kFrameBytes, 245);
    std::vector<std::uint8_t> scene_b(ShotCutAnalyzer::kFrameBytes, 0);
    for (std::size_t idx = 0; idx < ShotCutAnalyzer::kFrameBytes; ++idx) {
        scene_b[idx] = static_cast<std::uint8_t>(155 + ((idx % 160) / 4));
    }
    for (int f = 0; f < 20; ++f) detector.feed_bytes(scene_a.data(), scene_a.size());
    // 2-frame white camera/explosion flash at frames 20..21 returning to scene_a -> must be rejected!
    detector.feed_bytes(flash_frame.data(), flash_frame.size());
    detector.feed_bytes(flash_frame.data(), flash_frame.size());
    for (int f = 22; f < 40; ++f) detector.feed_bytes(scene_a.data(), scene_a.size());
    // Genuine hard cut to scene_b at frame 40 -> must be detected at exact frame 40 (00:00:01:15 @ 25fps)!
    for (int f = 40; f < 60; ++f) detector.feed_bytes(scene_b.data(), scene_b.size());
    detector.finish();
    const auto cut_tcs = detector.cut_timecodes();
    assert(cut_tcs.size() == 1);
    assert(cut_tcs[0].format() == "00:00:01:15");

    // Moving & deleting shot markers keeps XML sorted and valid
    assert(batch_doc.markers().size() == 2);
    const std::size_t moved_idx = batch_doc.set_marker_timecode(0, Timecode{0, 0, 6, 12});
    assert(moved_idx == 1);
    assert(batch_doc.markers()[1].timecode.format() == "00:00:06:12");
    assert(batch_doc.validate().empty());
    assert(batch_doc.remove_marker(moved_idx));
    assert(batch_doc.markers().size() == 1);
    assert(batch_doc.validate().empty());

    // Cutting a middle sub-segment ("morceau de réplique") splits surviving left & right segments cleanly
    SyncLineSpec three_part;
    three_part.role_id = "en_voice";
    three_part.track = 1;
    three_part.segments.push_back({"Part A ", Timecode{0, 0, 10, 0}, Timecode{0, 0, 11, 0}});
    three_part.segments.push_back({"Part B ", Timecode{0, 0, 11, 0}, Timecode{0, 0, 12, 0}});
    three_part.segments.push_back({"Part C", Timecode{0, 0, 12, 0}, Timecode{0, 0, 13, 0}});
    assert(batch_doc.add_lines_batch({three_part}, true, 1) == 1);
    assert(batch_doc.lines().size() == 2);
    assert(batch_doc.remove_line_segment(1, 1, 1));
    assert(batch_doc.lines().size() == 3);
    assert(batch_doc.lines()[1].text == "Part A ");
    assert(batch_doc.lines()[2].text == "Part C");
    assert(batch_doc.validate().empty());

    // Group move across tracks + timecode delta keeps XML events sorted and valid
    const auto moved_group = batch_doc.move_lines({1, 2}, -200, 0, 3);
    assert(moved_group.size() == 2);
    assert(batch_doc.lines()[moved_group[0]].track == 3);
    assert(batch_doc.lines()[moved_group[1]].track == 3);
    assert(batch_doc.lines()[moved_group[0]].lipsyncs.front().timecode.format() == "00:00:02:00");
    assert(batch_doc.validate().empty());

    // Merging selected cues combines text & spans and preserves DetX validity
    const int merged_idx = batch_doc.merge_lines({moved_group[0], moved_group[1]});
    assert(merged_idx >= 0);
    assert(batch_doc.lines().size() == 2);
    assert(batch_doc.lines()[static_cast<std::size_t>(merged_idx)].track == 3);
    assert(batch_doc.lines()[static_cast<std::size_t>(merged_idx)].text == "Part A Part C");
    assert(batch_doc.validate().empty());

    std::cout << "all C++ DetX tests passed\n";
}

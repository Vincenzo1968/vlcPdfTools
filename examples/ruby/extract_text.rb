#!/usr/bin/env ruby
# frozen_string_literal: true

# Extracts text from a PDF, or searches words in a PDF or folder.
#
#   ruby extract_text.rb file.pdf
#   ruby extract_text.rb folder "word1 word2"
#   ruby extract_text.rb folder "pre" --prefix
#   ruby extract_text.rb file.pdf --show-object=1
#   ruby extract_text.rb file.pdf --qdf
#   ruby extract_text.rb file.pdf --extractwordsfrom -c2 -l8

require_relative "vlcpdftools"

MODES = {
  "--prefix" => VlcPdfTools::MATCH_PREFIX,
  "--suffix" => VlcPdfTools::MATCH_SUFFIX,
  "--contains" => VlcPdfTools::MATCH_CONTAINS
}.freeze

def display_width(text)
  w = 0
  text.each_char do |ch|
    next if ch.match?(/\p{Mn}|\p{Me}|\p{Cf}/)

    cp = ch.ord
    if (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) ||
       (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
       (cp >= 0xFE10 && cp <= 0xFE6F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
       (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x20000 && cp <= 0x2FA1F)
      w += 2
    else
      w += 1
    end
  end
  w
end

def parse_pos_int(arg, prefix)
  val_str = arg[prefix.length..]
  return nil unless val_str && val_str.match?(/\A[0-9]+\z/)

  val = val_str.to_i
  val >= 1 && val <= 0x7FFFFFFF ? val : nil
end

# "MIN-MAX" with 1 <= MIN <= MAX, or nil.
def parse_range(value)
  m = value.match(/\A([0-9]+)-([0-9]+)\z/)
  return nil unless m

  low = m[1].to_i
  high = m[2].to_i
  low >= 1 && low <= high && high <= 0x7FFFFFFF ? [low, high] : nil
end

min_count = 0
min_length = 0
max_count = 0
max_length = 0
word_order = VlcPdfTools::WORD_ORDER_FREQ
filtered = []

ARGV.each do |a|
  if a.start_with?("--min-count=", "-c")
    pfx = a.start_with?("--min-count=") ? "--min-count=" : (a.start_with?("-c=") ? "-c=" : "-c")
    v = parse_pos_int(a, pfx)
    if v.nil?
      opt = pfx.chomp("=")
      req = opt.start_with?("--") ? "'=N'" : "N or '=N'"
      warn "Error: option '#{opt}' requires #{req} (positive integer >= 1)"
      exit 1
    end
    if max_count > 0
      warn "Error: '-c (--min-count)' and '--min-max-count' cannot be used together"
      exit 1
    end
    min_count = v
  elsif a.start_with?("--min-length=", "-l")
    pfx = a.start_with?("--min-length=") ? "--min-length=" : (a.start_with?("-l=") ? "-l=" : "-l")
    v = parse_pos_int(a, pfx)
    if v.nil?
      opt = pfx.chomp("=")
      req = opt.start_with?("--") ? "'=N'" : "N or '=N'"
      warn "Error: option '#{opt}' requires #{req} (positive integer >= 1)"
      exit 1
    end
    if max_length > 0
      warn "Error: '-l (--min-length)' and '--min-max-length' cannot be used together"
      exit 1
    end
    min_length = v
  elsif a.start_with?("--min-max-count=")
    r = parse_range(a.split("=", 2)[1])
    if r.nil?
      warn "Error: option '--min-max-count' requires '=MIN-MAX' (1 <= MIN <= MAX)"
      exit 1
    end
    if min_count > 0 && max_count == 0
      warn "Error: '-c (--min-count)' and '--min-max-count' cannot be used together"
      exit 1
    end
    min_count, max_count = r
  elsif a.start_with?("--min-max-length=")
    r = parse_range(a.split("=", 2)[1])
    if r.nil?
      warn "Error: option '--min-max-length' requires '=MIN-MAX' (1 <= MIN <= MAX)"
      exit 1
    end
    if min_length > 0 && max_length == 0
      warn "Error: '-l (--min-length)' and '--min-max-length' cannot be used together"
      exit 1
    end
    min_length, max_length = r
  elsif a == "--word-order=freq"
    word_order = VlcPdfTools::WORD_ORDER_FREQ
  elsif a == "--word-order=alpha"
    word_order = VlcPdfTools::WORD_ORDER_ALPHA
  else
    filtered << a
  end
end

use_layout = filtered.include?("--layout")
filtered.delete("--layout")
flags = filtered.select { |a| MODES.key?(a) }
pos = filtered.reject { |a| MODES.key?(a) }

if pos.empty? || pos.length > 4 || flags.length > 1 || (!flags.empty? && pos.length < 2)
  warn "usage: #{$PROGRAM_NAME} <file.pdf | folder> [words [--prefix | --suffix | --contains] | --info | --show-object=N | --qdf [from_page [to_page]] | --list-images | --extractwordsfrom [-c=N | --min-max-count=MIN-MAX] [-l=N | --min-max-length=MIN-MAX] [--word-order=freq|alpha]]"
  exit 1
end

path = pos[0]
arg2 = pos.length >= 2 ? pos[1] : ""
is_show_obj = arg2.start_with?("--show-object=")
is_qdf = (arg2 == "--qdf")
is_info = (arg2 == "--info")
is_list_imgs = (arg2 == "--list-images")
is_extract_words = (arg2 == "--extractwordsfrom")
words = (!is_show_obj && !is_qdf && !is_info && !is_list_imgs && !is_extract_words) ? arg2 : ""

if (min_count > 0 || min_length > 0) && !is_extract_words
  warn "Error: word count and length filters can only be used together with '--extractwordsfrom'"
  exit 1
end

$stdout.set_encoding(Encoding::UTF_8)

VlcPdfTools::Context.open do |ctx|
  warn "libvlcpdftools #{VlcPdfTools.version}"
  ctx.on_message do |lvl, f, m|
    tag = %w[INFO WARNING ERROR][lvl] || "INFO"
    warn "[#{tag}] #{f.empty? ? "" : "#{f}: "}#{m}"
  end

  if is_info
    $stdout.write(ctx.pdf_info(path))
    exit 0
  end

  if is_show_obj
    obj_num = arg2.split("=", 2)[1].to_i
    $stdout.binmode
    $stdout.write(ctx.get_object(path, obj_num, decode_stream: true))
    exit 0
  end

  if is_qdf
    from_p = pos.length >= 3 ? pos[2].to_i : 0
    to_p = pos.length >= 4 ? pos[3].to_i : 0
    $stdout.binmode
    $stdout.write(ctx.export_qdf(path, decode_streams: true, from_page: from_p, to_page: to_p))
    exit 0
  end

  if is_list_imgs
    ctx.extract_images(path, fmt: VlcPdfTools::IMG_FMT_LIST) do |_f, info, _data|
      puts format("page=%d idx=%d %dx%d color=%s enc=%s obj=%d",
                  info.page_number, info.image_index, info.width, info.height,
                  info.color_space, info.encoding, info.obj_num)
      true
    end
    exit 0
  end

  if is_extract_words
    items = ctx.extract_words(path, word_order)
    rows = []
    max_word_w = 15
    max_count_w = 6
    items.each do |w, cnt|
      next if min_count > 0 && cnt < min_count
      next if max_count > 0 && cnt > max_count
      next if min_length > 0 && w.length < min_length
      next if max_length > 0 && w.length > max_length

      dw = display_width(w)
      max_word_w = dw if dw > max_word_w
      cnt_w = cnt.to_s.length
      max_count_w = cnt_w if cnt_w > max_count_w
      rows << [w, cnt, dw]
    end
    table_w = max_word_w + 3 + max_count_w + 2
    banner_w = [table_w, 22 + path.length].max
    puts "=" * banner_w
    puts "EXTRACTED WORDS FROM: #{path}"
    puts "=" * banner_w
    puts "#{"WORD".ljust(max_word_w)} | #{"COUNT".rjust(max_count_w)} |"
    puts "-" * table_w
    rows.each do |w, cnt, dw|
      puts "#{w}#{" " * (max_word_w - dw)} | #{cnt.to_s.rjust(max_count_w)} |"
    end
    puts "=" * table_w
    exit 0
  end

  ctx.layout = true if use_layout
  ctx.on_file_start { |f| puts "== #{f}" }
  if !words.empty?
    ctx.search_words = words
    ctx.match_mode = MODES[flags[0]] unless flags.empty?
    ctx.on_word_found do |_f, page, w|
      n = ctx.last_match_count
      puts "\u200E  '#{w}' found on page #{page} (#{n} #{n == 1 ? "occurrence" : "occurrences"})"
      true
    end
  else
    ctx.on_page_text do |_f, page, text|
      puts "--- page #{page} ---\n#{text}"
      true
    end
  end

  st = File.directory?(path) ? ctx.process_directory(path) : ctx.process_file(path)
  done, errs, warns = ctx.stats
  warn "#{done} file(s), #{errs} with errors, #{warns} with warnings"
  if st != VlcPdfTools::VLCPDF_OK && st != VlcPdfTools::VLCPDF_ERR_ENCRYPTED
    warn "#{VlcPdfTools.status_string(st)}: #{ctx.last_error}"
    exit(st == VlcPdfTools::VLCPDF_ERR_FILE_ERRORS ? 2 : 1)
  end
end

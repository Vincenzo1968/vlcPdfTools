# frozen_string_literal: true

# vlcpdftools.rb -- Ruby binding (Fiddle) for libvlcpdftools. No external gems, Ruby >= 3.0.
#
#   require_relative "vlcpdftools"
#   VlcPdfTools::Context.open do |ctx|
#     ctx.on_page_text { |_file, page, text| puts "#{page}: #{text}"; true }
#     ctx.process_file("document.pdf")
#   end
#
# Set VLCPDFTOOLS_LIB to a full library path if needed.

require "fiddle"
require "fiddle/import"
require "rbconfig"

module VlcPdfTools
  VLCPDF_OK                   = 0
  VLCPDF_ERR_INVALID_ARGUMENT = 1
  VLCPDF_ERR_OUT_OF_MEMORY    = 2
  VLCPDF_ERR_FILE_OPEN        = 3
  VLCPDF_ERR_NOT_A_PDF        = 4
  VLCPDF_ERR_CORRUPTED        = 5
  VLCPDF_ERR_ENCRYPTED        = 6
  VLCPDF_ERR_UNSUPPORTED      = 7
  VLCPDF_ERR_CANCELLED        = 8
  VLCPDF_ERR_FILE_ERRORS      = 9
  VLCPDF_ERR_INTERNAL         = 99

  MSG_INFO    = 0
  MSG_WARNING = 1
  MSG_ERROR   = 2

  OPT_SORT_GLYPHS           = 1
  OPT_SHOW_ERRORS           = 2
  OPT_SHOW_WARNINGS         = 3
  OPT_MATCH_MODE            = 4
  OPT_LAYOUT                = 5
  OPT_DEHYPHENATE           = 6
  OPT_SENTENCE_EXACT_SPACES = 7

  DEHYPHENATE_NONE = 0
  DEHYPHENATE_SOFT = 1
  DEHYPHENATE_ALL  = 2

  MATCH_WORD     = 0
  MATCH_PREFIX   = 1
  MATCH_SUFFIX   = 2
  MATCH_CONTAINS = 3

  IMG_TYPE_IMAGE = 0
  IMG_TYPE_MASK  = 1
  IMG_TYPE_SMASK = 2

  IMG_FMT_LIST = 0
  IMG_FMT_ALL  = 1
  IMG_FMT_PNG  = 2
  IMG_FMT_JPEG = 3
  IMG_FMT_PPM  = 4

  WORD_ORDER_FREQ  = 0
  WORD_ORDER_ALPHA = 1

  class Error < StandardError
    attr_reader :status

    def initialize(status, message)
      super(message)
      @status = status
    end
  end

  ImageInfo = Struct.new(
    :page_number, :image_index, :obj_num, :obj_gen, :is_inline, :image_type,
    :width, :height, :components, :bits_per_component, :interpolated,
    :x_ppi, :y_ppi, :encoded_size, :color_space, :encoding, :suggested_ext,
    keyword_init: true
  )

  module Native
    extend Fiddle::Importer

    def self.load_library!
      candidates = []
      env = ENV["VLCPDFTOOLS_LIB"]
      candidates << env if env && !env.empty?

      host_os = RbConfig::CONFIG["host_os"]
      if host_os =~ /mswin|mingw|cygwin/i
        candidates.concat(["vlcpdftools.dll", "libvlcpdftools-0.dll"])
      elsif host_os =~ /darwin/i
        candidates.concat(["libvlcpdftools.0.dylib", "libvlcpdftools.dylib"])
      else
        candidates.concat(["libvlcpdftools.so.0", "libvlcpdftools.so"])
      end

      last_err = nil
      candidates.each do |name|
        begin
          dlload(name)
          return
        rescue Fiddle::DLError => e
          last_err = e
        end
      end
      raise LoadError, "libvlcpdftools not found (set VLCPDFTOOLS_LIB): #{last_err}"
    end

    load_library!

    ImageInfoRaw = struct [
      "int page_number",
      "int image_index",
      "int obj_num",
      "int obj_gen",
      "int is_inline",
      "int image_type",
      "int width",
      "int height",
      "int components",
      "int bits_per_component",
      "int interpolated",
      "double x_ppi",
      "double y_ppi",
      "size_t encoded_size",
      "const char *color_space",
      "const char *encoding",
      "const char *suggested_ext"
    ]

    extern "const char *vlcpdf_GetVersion()"
    extern "void vlcpdf_GetVersionNumbers(int *, int *, int *)"
    extern "int vlcpdf_IsCompatible(int, int, int)"
    extern "const char *vlcpdf_StatusString(int)"
    extern "const char *vlcpdf_GetLastError(void *)"
    extern "int vlcpdf_Init()"
    extern "void vlcpdf_Shutdown()"
    extern "void *vlcpdf_CreateContext()"
    extern "void vlcpdf_DestroyContext(void *)"
    extern "void vlcpdf_SetFileStartCallback(void *, void *, void *)"
    extern "void vlcpdf_SetPageStartCallback(void *, void *, void *)"
    extern "void vlcpdf_SetPageTextCallback(void *, void *, void *)"
    extern "void vlcpdf_SetWordFoundCallback(void *, void *, void *)"
    extern "void vlcpdf_SetMessageCallback(void *, void *, void *)"
    extern "int vlcpdf_SetSearchWords(void *, const char *)"
    extern "int vlcpdf_SetSearchSentence(void *, const char *)"
    extern "unsigned int vlcpdf_GetLastMatchCount(void *)"
    extern "int vlcpdf_ExtractWords(void *, const char *, int, void *, void *)"
    extern "int vlcpdf_SetPageRange(void *, int, int)"
    extern "int vlcpdf_SetOptionInt(void *, int, long long)"
    extern "int vlcpdf_ProcessFile(void *, const char *)"
    extern "int vlcpdf_ProcessDirectory(void *, const char *, int)"
    extern "int vlcpdf_GetObject(void *, const char *, int, int, void *, void *)"
    extern "int vlcpdf_ExportQdf(void *, const char *, int, void *, void *)"
    extern "int vlcpdf_ExtractImages(void *, const char *, int, void *, void *)"
    extern "int vlcpdf_GetPdfInfo(void *, const char *, void **)"
    extern "void vlcpdf_Free(void *)"
    extern "void vlcpdf_GetStats(void *, long long *, long long *, long long *)"
  end

  @init_mutex = Mutex.new
  @init_count = 0

  def self.ptr_to_utf8(ptr, len = nil)
    return +"" if ptr.nil?
    addr = ptr.to_i
    return +"" if addr == 0

    p = ptr.is_a?(Fiddle::Pointer) ? ptr : Fiddle::Pointer.new(addr)
    str = len ? (len > 0 ? p[0, len] : +"") : p.to_s
    str.force_encoding(Encoding::UTF_8)
  end

  def self.version
    ptr_to_utf8(Native.vlcpdf_GetVersion)
  end

  def self.version_numbers
    maj = Fiddle::Pointer.malloc(4, Fiddle::RUBY_FREE)
    min = Fiddle::Pointer.malloc(4, Fiddle::RUBY_FREE)
    pat = Fiddle::Pointer.malloc(4, Fiddle::RUBY_FREE)
    Native.vlcpdf_GetVersionNumbers(maj, min, pat)
    [maj[0, 4].unpack1("l"), min[0, 4].unpack1("l"), pat[0, 4].unpack1("l")]
  end

  def self.compatible?(major, minor = 0, patch = 0)
    Native.vlcpdf_IsCompatible(major, minor, patch) != 0
  end

  def self.status_string(status)
    ptr_to_utf8(Native.vlcpdf_StatusString(status))
  end

  def self.init
    @init_mutex.synchronize do
      if @init_count == 0
        st = Native.vlcpdf_Init
        raise Error.new(st, "vlcpdf_Init: #{status_string(st)}") if st != VLCPDF_OK
      end
      @init_count += 1
    end
  end

  def self.shutdown
    @init_mutex.synchronize do
      if @init_count > 0
        @init_count -= 1
        Native.vlcpdf_Shutdown if @init_count == 0
      end
    end
  end

  class Context
    def self.open
      ctx = new
      return ctx unless block_given?

      begin
        yield ctx
      ensure
        ctx.close
      end
    end

    def initialize
      VlcPdfTools.init
      @h = Native.vlcpdf_CreateContext
      if @h.nil? || @h.to_i == 0
        VlcPdfTools.shutdown
        raise Error.new(VLCPDF_ERR_OUT_OF_MEMORY, "vlcpdf_CreateContext failed")
      end
      @cb = {}
      @pending = nil
    end

    def close
      return if @h.nil?

      Native.vlcpdf_DestroyContext(@h)
      @h = nil
      @cb.clear
      VlcPdfTools.shutdown
    end

    def last_error
      VlcPdfTools.ptr_to_utf8(Native.vlcpdf_GetLastError(@h))
    end

    def search_words=(words)
      check(Native.vlcpdf_SetSearchWords(@h, words.to_s.encode(Encoding::UTF_8)))
    end

    def search_sentence=(sentence)
      check(Native.vlcpdf_SetSearchSentence(@h, sentence.to_s.encode(Encoding::UTF_8)))
    end

    def sentence_exact_spaces=(on)
      check(Native.vlcpdf_SetOptionInt(@h, OPT_SENTENCE_EXACT_SPACES, on ? 1 : 0))
    end

    def last_match_count
      Native.vlcpdf_GetLastMatchCount(@h).to_i
    end

    def set_page_range(first = 0, last = 0)
      check(Native.vlcpdf_SetPageRange(@h, first, last))
    end

    def sort_glyphs_by_row=(on)
      check(Native.vlcpdf_SetOptionInt(@h, OPT_SORT_GLYPHS, on ? 1 : 0))
    end

    def layout=(on)
      check(Native.vlcpdf_SetOptionInt(@h, OPT_LAYOUT, on ? 1 : 0))
    end

    def dehyphenate_mode=(mode)
      check(Native.vlcpdf_SetOptionInt(@h, OPT_DEHYPHENATE, mode.to_i))
    end

    def match_mode=(mode)
      check(Native.vlcpdf_SetOptionInt(@h, OPT_MATCH_MODE, mode.to_i))
    end

    def on_file_start(&block)
      cb = Fiddle::Closure::BlockCaller.new(
        Fiddle::TYPE_VOID, [Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP]
      ) do |_u, f|
        guard(nil) { block.call(VlcPdfTools.ptr_to_utf8(f)) }
      end
      @cb[:file_start] = cb
      Native.vlcpdf_SetFileStartCallback(@h, cb, nil)
    end

    def on_page_text(&block)
      cb = Fiddle::Closure::BlockCaller.new(
        Fiddle::TYPE_INT,
        [Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP, Fiddle::TYPE_INT, Fiddle::TYPE_VOIDP, Fiddle::TYPE_SIZE_T]
      ) do |_u, f, page, text, len|
        guard(1) { block.call(VlcPdfTools.ptr_to_utf8(f), page, VlcPdfTools.ptr_to_utf8(text, len)) == false ? 1 : 0 }
      end
      @cb[:page_text] = cb
      Native.vlcpdf_SetPageTextCallback(@h, cb, nil)
    end

    def on_word_found(&block)
      cb = Fiddle::Closure::BlockCaller.new(
        Fiddle::TYPE_INT,
        [Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP, Fiddle::TYPE_INT, Fiddle::TYPE_VOIDP]
      ) do |_u, f, page, w|
        guard(1) { block.call(VlcPdfTools.ptr_to_utf8(f), page, VlcPdfTools.ptr_to_utf8(w)) == false ? 1 : 0 }
      end
      @cb[:word_found] = cb
      Native.vlcpdf_SetWordFoundCallback(@h, cb, nil)
    end

    def on_message(&block)
      cb = Fiddle::Closure::BlockCaller.new(
        Fiddle::TYPE_VOID,
        [Fiddle::TYPE_VOIDP, Fiddle::TYPE_INT, Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP]
      ) do |_u, lvl, f, msg|
        guard(nil) { block.call(lvl, VlcPdfTools.ptr_to_utf8(f), VlcPdfTools.ptr_to_utf8(msg)) }
      end
      @cb[:message] = cb
      Native.vlcpdf_SetMessageCallback(@h, cb, nil)
    end

    def pdf_info(path)
      out_ptr = Fiddle::Pointer.malloc(Fiddle::SIZEOF_VOIDP, Fiddle::RUBY_FREE)
      check(Native.vlcpdf_GetPdfInfo(@h, encode_path(path), out_ptr))
      raw_addr = out_ptr[0, Fiddle::SIZEOF_VOIDP].unpack1("J")
      return +"" if raw_addr == 0

      begin
        VlcPdfTools.ptr_to_utf8(raw_addr)
      ensure
        Native.vlcpdf_Free(raw_addr)
      end
    end

    def extract_words(path, order = WORD_ORDER_FREQ, &block)
      items = block ? nil : []
      cb = Fiddle::Closure::BlockCaller.new(
        Fiddle::TYPE_INT,
        [Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP, -Fiddle::TYPE_INT]
      ) do |_u, f, w, cnt|
        guard(1) do
          if items
            items << [VlcPdfTools.ptr_to_utf8(w), cnt.to_i]
            0
          else
            block.call(VlcPdfTools.ptr_to_utf8(f), VlcPdfTools.ptr_to_utf8(w), cnt.to_i) == false ? 1 : 0
          end
        end
      end
      st = run(Native.vlcpdf_ExtractWords(@h, encode_path(path), order.to_i, cb, nil))
      if items
        check(st)
        items
      else
        st
      end
    end

    def process_file(path)
      run(Native.vlcpdf_ProcessFile(@h, encode_path(path)))
    end

    def process_directory(path, recursive: true)
      run(Native.vlcpdf_ProcessDirectory(@h, encode_path(path), recursive ? 1 : 0))
    end

    def get_object(path, obj_num, decode_stream: true, &block)
      chunks = block ? nil : []
      cb = Fiddle::Closure::BlockCaller.new(
        Fiddle::TYPE_INT,
        [Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP, Fiddle::TYPE_INT, Fiddle::TYPE_INT, Fiddle::TYPE_VOIDP, Fiddle::TYPE_SIZE_T]
      ) do |_u, f, num, is_stm, ptr, n|
        guard(0) do
          chunk = (n > 0 && ptr && ptr.to_i != 0) ? Fiddle::Pointer.new(ptr.to_i)[0, n] : "".b
          if chunks
            chunks << chunk
            1
          else
            block.call(VlcPdfTools.ptr_to_utf8(f), num, is_stm != 0, chunk) == false ? 0 : 1
          end
        end
      end
      st = run(Native.vlcpdf_GetObject(@h, encode_path(path), obj_num.to_i, decode_stream ? 1 : 0, cb, nil))
      if chunks
        check(st)
        chunks.join
      else
        st
      end
    end

    def export_qdf(path, decode_streams: true, from_page: 0, to_page: 0, &block)
      set_page_range(from_page, to_page) if from_page > 0 || to_page > 0
      chunks = block ? nil : []
      cb = Fiddle::Closure::BlockCaller.new(
        Fiddle::TYPE_INT,
        [Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP, Fiddle::TYPE_SIZE_T]
      ) do |_u, f, ptr, n|
        guard(0) do
          chunk = (n > 0 && ptr && ptr.to_i != 0) ? Fiddle::Pointer.new(ptr.to_i)[0, n] : "".b
          if chunks
            chunks << chunk
            1
          else
            block.call(VlcPdfTools.ptr_to_utf8(f), chunk) == false ? 0 : 1
          end
        end
      end
      st = run(Native.vlcpdf_ExportQdf(@h, encode_path(path), decode_streams ? 1 : 0, cb, nil))
      if chunks
        check(st)
        chunks.join
      else
        st
      end
    end

    def extract_images(path, fmt: IMG_FMT_ALL, &block)
      items = block ? nil : []
      cb = Fiddle::Closure::BlockCaller.new(
        Fiddle::TYPE_INT,
        [Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP, Fiddle::TYPE_SIZE_T]
      ) do |_u, f, info_ptr, ptr, n|
        guard(0) do
          raw = Native::ImageInfoRaw.new(info_ptr)
          info = ImageInfo.new(
            page_number: raw.page_number,
            image_index: raw.image_index,
            obj_num: raw.obj_num,
            obj_gen: raw.obj_gen,
            is_inline: raw.is_inline != 0,
            image_type: raw.image_type,
            width: raw.width,
            height: raw.height,
            components: raw.components,
            bits_per_component: raw.bits_per_component,
            interpolated: raw.interpolated != 0,
            x_ppi: raw.x_ppi,
            y_ppi: raw.y_ppi,
            encoded_size: raw.encoded_size,
            color_space: VlcPdfTools.ptr_to_utf8(raw.color_space),
            encoding: VlcPdfTools.ptr_to_utf8(raw.encoding),
            suggested_ext: VlcPdfTools.ptr_to_utf8(raw.suggested_ext)
          )
          data = (n > 0 && ptr && ptr.to_i != 0) ? Fiddle::Pointer.new(ptr.to_i)[0, n] : "".b
          if items
            items << [info, data]
            1
          else
            block.call(VlcPdfTools.ptr_to_utf8(f), info, data) == false ? 0 : 1
          end
        end
      end
      st = run(Native.vlcpdf_ExtractImages(@h, encode_path(path), fmt.to_i, cb, nil))
      if items
        check(st)
        items
      else
        st
      end
    end

    def stats
      p = Fiddle::Pointer.malloc(8, Fiddle::RUBY_FREE)
      e = Fiddle::Pointer.malloc(8, Fiddle::RUBY_FREE)
      w = Fiddle::Pointer.malloc(8, Fiddle::RUBY_FREE)
      Native.vlcpdf_GetStats(@h, p, e, w)
      [p[0, 8].unpack1("q"), e[0, 8].unpack1("q"), w[0, 8].unpack1("q")]
    end

    private

    def encode_path(path)
      path.to_s.encode(Encoding::UTF_8)
    end

    def check(st)
      raise Error.new(st, "#{VlcPdfTools.status_string(st)}: #{last_error}") if st != VLCPDF_OK
    end

    def guard(default)
      yield
    rescue Exception => e
      @pending = e
      default
    end

    def run(st)
      if @pending
        e = @pending
        @pending = nil
        raise e
      end
      st
    end
  end
end

#include "audioextractionservice.h"
#include "media_raii.h"

#include <QFileInfo>
#include <QSaveFile>


extern "C" {
#include <libavutil/audio_fifo.h>
}

namespace {
int writeBytes(void *opaque, uint8_t *data, int size)
{
    auto &file = *static_cast<QSaveFile *>(opaque);
    return file.write(reinterpret_cast<const char *>(data), size) == size ? size : AVERROR(EIO);
}

int64_t seekOutput(void *opaque, int64_t offset, int whence)
{
    auto &file = *static_cast<QSaveFile *>(opaque);
    whence &= ~AVSEEK_FORCE;
    if (whence == AVSEEK_SIZE)
        return file.size();
    int64_t base = 0;
    if (whence == SEEK_CUR)
        base = file.pos();
    else if (whence == SEEK_END)
        base = file.size();
    else if (whence != SEEK_SET)
        return AVERROR(EINVAL);
    if (base < 0 || offset < -base || offset > INT64_MAX - base)
        return AVERROR(EINVAL);
    return file.seek(base + offset) ? base + offset : AVERROR(EIO);
}

// The muxer writes only to QSaveFile's temporary file. commit() also checks
// the final device flush/close before atomically replacing the destination.
struct Output {
    explicit Output(const QString &name) : file(name) {}
    ~Output()
    {
        if (io) {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
        avformat_free_context(format);
    }

    bool open()
    {
        if (!file.open(QIODevice::WriteOnly))
            return false;
        constexpr int bufferSize = 32768;
        auto *buffer = static_cast<uint8_t *>(av_malloc(bufferSize));
        if (!buffer)
            return false;
        io = avio_alloc_context(buffer, bufferSize, 1, &file, nullptr, writeBytes, seekOutput);
        if (!io) {
            av_free(buffer);
            return false;
        }
        format->flags |= AVFMT_FLAG_CUSTOM_IO;
        format->pb = io;
        return avformat_write_header(format, nullptr) >= 0 && !io->error;
    }

    bool finish()
    {
        if (av_write_trailer(format) < 0)
            return false;
        avio_flush(io);
        return !io->error && file.flush() && file.commit();
    }

    QSaveFile file;
    AVFormatContext *format = nullptr;
    AVIOContext *io = nullptr;
};

AvFramePtr makeAudioFrame(const AVCodecContext *encoder, int samples)
{
    AvFramePtr frame(av_frame_alloc());
    if (!frame || samples <= 0)
        return {};
    frame->format = encoder->sample_fmt;
    frame->sample_rate = encoder->sample_rate;
    frame->channel_layout = encoder->channel_layout;
    frame->channels = encoder->channels;
    frame->nb_samples = samples;
    if (av_frame_get_buffer(frame.get(), 0) < 0)
        return {};
    return frame;
}

class Transcoder {
public:
    bool open(AVStream *source, Output &output, AVCodecID codecId)
    {
        const AVCodec *inputCodec = avcodec_find_decoder(source->codecpar->codec_id);
        const AVCodec *outputCodec = avcodec_find_encoder(codecId);
        if (!inputCodec || !outputCodec)
            return false;
        decoder.reset(avcodec_alloc_context3(inputCodec));
        encoder.reset(avcodec_alloc_context3(outputCodec));
        if (!decoder || !encoder || !decoded || !packet ||
            avcodec_parameters_to_context(decoder.get(), source->codecpar) < 0 ||
            avcodec_open2(decoder.get(), inputCodec, nullptr) < 0 ||
            decoder->sample_rate <= 0 || decoder->channels <= 0)
            return false;
        const auto layout = decoder->channel_layout ? decoder->channel_layout
                                : av_get_default_channel_layout(decoder->channels);
        if (!layout || av_get_channel_layout_nb_channels(layout) != decoder->channels)
            return false;
        encoder->channel_layout = layout;
        encoder->channels = decoder->channels;
        encoder->sample_rate = decoder->sample_rate;
        encoder->sample_fmt = outputCodec->sample_fmts ? outputCodec->sample_fmts[0] : AV_SAMPLE_FMT_S16;
        encoder->time_base = AVRational{1, encoder->sample_rate};
        if (output.format->oformat->flags & AVFMT_GLOBALHEADER)
            encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (avcodec_open2(encoder.get(), outputCodec, nullptr) < 0)
            return false;

        target = output.format;
        stream = target->streams[0];
        stream->time_base = encoder->time_base;
        if (avcodec_parameters_from_context(stream->codecpar, encoder.get()) < 0)
            return false;
        fifo.reset(av_audio_fifo_alloc(encoder->sample_fmt, encoder->channels, 1));
        inputFormat = decoder->sample_fmt;
        resampler.reset(swr_alloc_set_opts(nullptr, encoder->channel_layout, encoder->sample_fmt,
                            encoder->sample_rate, layout, decoder->sample_fmt, decoder->sample_rate, 0, nullptr));
        return fifo && resampler && swr_init(resampler.get()) >= 0;
    }

    bool decode(const AVPacket *input)
    {
        if (avcodec_send_packet(decoder.get(), input) < 0)
            return false;
        int status;
        while ((status = avcodec_receive_frame(decoder.get(), decoded.get())) >= 0) {
            // Reject mid-stream format changes before passing plane pointers to swr.
            if (decoded->channels != encoder->channels || decoded->sample_rate != encoder->sample_rate ||
                decoded->format != inputFormat ||
                (decoded->channel_layout && decoded->channel_layout != encoder->channel_layout) ||
                !decoded->extended_data)
                return false;
            if (!convert(decoded.get()))
                return false;
            av_frame_unref(decoded.get());
        }
        return input ? status == AVERROR(EAGAIN) : status == AVERROR_EOF;
    }

    bool finish()
    {
        return decode(nullptr) && convert(nullptr) && drainFifo(true) && encode(nullptr);
    }

private:
    bool convert(AVFrame *input)
    {
        const int samples = input ? input->nb_samples : 0;
        const int capacity = swr_get_out_samples(resampler.get(), samples);
        if (capacity < 0) return false;
        if (!capacity) return !samples;
        auto converted = makeAudioFrame(encoder.get(), capacity);
        if (!converted) return false;
        const int count = swr_convert(resampler.get(), converted->extended_data, capacity,
                         input ? const_cast<const uint8_t **>(input->extended_data) : nullptr, samples);
        if (count < 0) return false;
        if (count && av_audio_fifo_write(fifo.get(), reinterpret_cast<void **>(converted->extended_data), count) != count)
            return false;
        return drainFifo(false);
    }

    bool drainFifo(bool final)
    {
        int available;
        while ((available = av_audio_fifo_size(fifo.get())) > 0) {
            if (!final && encoder->frame_size > available) break;
            const int count = encoder->frame_size ? qMin(encoder->frame_size, available) : available;
            auto frame = makeAudioFrame(encoder.get(), count);
            if (!frame || av_audio_fifo_read(fifo.get(), reinterpret_cast<void **>(frame->extended_data), count) != count)
                return false;
            frame->pts = nextPts;
            nextPts += count;
            if (!encode(frame.get())) return false;
        }
        return true;
    }

    bool encode(AVFrame *frame)
    {
        if (avcodec_send_frame(encoder.get(), frame) < 0) return false;
        int status;
        while ((status = avcodec_receive_packet(encoder.get(), packet.get())) >= 0) {
            av_packet_rescale_ts(packet.get(), encoder->time_base, stream->time_base);
            packet->stream_index = stream->index;
            if (av_interleaved_write_frame(target, packet.get()) < 0 || target->pb->error)
                return false;
        }
        return frame ? status == AVERROR(EAGAIN) : status == AVERROR_EOF;
    }

    AvCodecContextPtr decoder, encoder;
    AvFramePtr decoded{av_frame_alloc()};
    AvPacketPtr packet{av_packet_alloc()};
    AVSampleFormat inputFormat = AV_SAMPLE_FMT_NONE;
    SwrContextPtr resampler;
    std::unique_ptr<AVAudioFifo, decltype(&av_audio_fifo_free)> fifo{nullptr, av_audio_fifo_free};
    AVFormatContext *target = nullptr;
    AVStream *stream = nullptr;
    int64_t nextPts = 0;
};
}

bool AudioExtractionService::extract(const QString &inputFile, const QString &outputFile)
{
    if (QFileInfo(inputFile) == QFileInfo(outputFile))
        return false;
    AVFormatContext *rawInput = nullptr;
    if (avformat_open_input(&rawInput, inputFile.toUtf8().constData(), nullptr, nullptr) < 0)
        return false;
    AvFormatContextPtr input(rawInput);
    if (avformat_find_stream_info(input.get(), nullptr) < 0)
        return false;
    const int index = av_find_best_stream(input.get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (index < 0) return false;
    AVStream *source = input->streams[index];
    Output output(outputFile);
    if (avformat_alloc_output_context2(&output.format, nullptr, nullptr, outputFile.toUtf8().constData()) < 0 ||
        !output.format || (output.format->oformat->flags & AVFMT_NOFILE))
        return false;
    AVStream *stream = avformat_new_stream(output.format, nullptr);
    if (!stream) return false;
    const auto *format = output.format->oformat;
    const bool wav = QFileInfo(outputFile).suffix().compare("wav", Qt::CaseInsensitive) == 0;
    const bool copy = !wav && (source->codecpar->codec_id == format->audio_codec ||
                      avformat_query_codec(format, source->codecpar->codec_id, FF_COMPLIANCE_NORMAL) == 1);
    Transcoder transcoder;
    if (copy) {
        if (avcodec_parameters_copy(stream->codecpar, source->codecpar) < 0) return false;
        stream->codecpar->codec_tag = 0;
        stream->time_base = source->time_base;
    } else if (!transcoder.open(source, output, wav ? AV_CODEC_ID_PCM_S16LE : format->audio_codec)) {
        return false;
    }
    AvPacketPtr packet(av_packet_alloc());
    if (!packet || !output.open()) return false;
    int status;
    while ((status = av_read_frame(input.get(), packet.get())) >= 0) {
        if (packet->stream_index == index) {
            if (packet->flags & AV_PKT_FLAG_CORRUPT) return false;
            if (copy) {
                av_packet_rescale_ts(packet.get(), source->time_base, stream->time_base);
                packet->stream_index = stream->index;
                if (av_interleaved_write_frame(output.format, packet.get()) < 0 || output.io->error)
                    return false;
            } else if (!transcoder.decode(packet.get())) {
                return false;
            }
        }
        av_packet_unref(packet.get());
    }
    return status == AVERROR_EOF && (!input->pb || !input->pb->error) &&
           (copy || transcoder.finish()) && output.finish();
}

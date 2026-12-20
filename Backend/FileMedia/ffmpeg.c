#include "TKPFileMedia.h"
#ifdef TKP_MEDIA_FFMPEG
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/dict.h>
#include <libavutil/imgutils.h>
#include <libavutil/mem.h>
#include <libswscale/swscale.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct FileInput {
    int fd;
    int64_t offset, length;
    struct timespec deadline;
    AVIOContext *io;
    AVFormatContext *format;
} FileInput;

static int interrupted(void *opaque) {
    FileInput *input=opaque;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC,&now);
    return now.tv_sec>input->deadline.tv_sec ||
        (now.tv_sec==input->deadline.tv_sec&&now.tv_nsec>=input->deadline.tv_nsec);
}
static int read_data(void *opaque,uint8_t *buffer,int size) {
    FileInput *input=opaque;
    if (interrupted(input)) return AVERROR_EXIT;
    ssize_t count;
    do { count=pread(input->fd,buffer,(size_t)size,input->offset); } while(count<0&&errno==EINTR);
    if(count<0)return AVERROR(errno);
    if(!count)return AVERROR_EOF;
    input->offset+=count;
    return (int)count;
}
static int64_t seek_data(void *opaque,int64_t offset,int whence) {
    FileInput *input=opaque;
    if(whence==AVSEEK_SIZE)return input->length;
    whence&=~AVSEEK_FORCE;
    int64_t base=whence==SEEK_SET?0:whence==SEEK_CUR?input->offset:whence==SEEK_END?input->length:-1;
    if(base<0||offset < -base || (offset>0 && base>INT64_MAX-offset))return AVERROR(EINVAL);
    input->offset=base+offset;
    return input->offset;
}
static void close_input(FileInput *input) {
    avformat_close_input(&input->format);
    if(input->io){av_freep(&input->io->buffer);avio_context_free(&input->io);}
}
static int open_input(FileInput *input,int descriptor) {
    memset(input,0,sizeof *input);
    input->fd=descriptor;
    struct stat info;
    if(fstat(descriptor,&info)!=0 || !S_ISREG(info.st_mode))return -1;
    input->length=info.st_size;
    clock_gettime(CLOCK_MONOTONIC,&input->deadline);
    input->deadline.tv_sec+=3;
    uint8_t *buffer=av_malloc(32768);
    if(!buffer)return -1;
    input->io=avio_alloc_context(buffer,32768,0,input,read_data,NULL,seek_data);
    if(!input->io){av_free(buffer);return -1;}
    input->format=avformat_alloc_context();
    if(!input->format){close_input(input);return -1;}
    input->format->pb=input->io;
    input->format->flags|=AVFMT_FLAG_CUSTOM_IO;
    input->format->probesize=2*1024*1024;
    input->format->max_analyze_duration=2*AV_TIME_BASE;
    input->format->max_streams=64;
    input->format->interrupt_callback=(AVIOInterruptCB){interrupted,input};
    if(avformat_open_input(&input->format,NULL,NULL,NULL)<0 ||
       avformat_find_stream_info(input->format,NULL)<0){close_input(input);return -1;}
    return 0;
}
static char *tag(AVDictionary *format,AVDictionary *stream,const char *key) {
    const AVDictionaryEntry *entry=av_dict_get(format,key,NULL,0);
    if(!entry)entry=av_dict_get(stream,key,NULL,0);
    if(!entry||!entry->value)return NULL;
    size_t length=strnlen(entry->value,4096);
    return strndup(entry->value,length);
}
static uint32_t numeric_tag(AVDictionary *format,AVDictionary *stream,const char *key) {
    char *value=tag(format,stream,key);
    if(!value)return 0;
    unsigned long number=strtoul(value,NULL,10);
    free(value);
    return number<=UINT32_MAX?(uint32_t)number:0;
}
int TKPFileMediaProbe(int descriptor,TKPFileMediaInfo *info) {
    if(!info)return -1;
    memset(info,0,sizeof *info);info->duration=-1;
    FileInput input;
    if(open_input(&input,descriptor)<0)return -1;
    AVFormatContext *format=input.format;
    AVDictionary *stream=NULL;
    int audio=av_find_best_stream(format,AVMEDIA_TYPE_AUDIO,-1,-1,NULL,0);
    if(audio>=0)stream=format->streams[audio]->metadata;
    info->title=tag(format->metadata,stream,"title");
    info->artist=tag(format->metadata,stream,"artist");
    info->album=tag(format->metadata,stream,"album");
    info->albumArtist=tag(format->metadata,stream,"album_artist");
    info->genre=tag(format->metadata,stream,"genre");
    info->track=numeric_tag(format->metadata,stream,"track");
    info->disc=numeric_tag(format->metadata,stream,"disc");
    if(format->duration>=0)info->duration=(double)format->duration/AV_TIME_BASE;
    for(unsigned i=0;i<format->nb_streams;i++) {
        AVStream *s=format->streams[i];
        if(s->codecpar->codec_type!=AVMEDIA_TYPE_VIDEO)continue;
        if(s->disposition&AV_DISPOSITION_ATTACHED_PIC) {
            if(!info->artwork&&s->attached_pic.size>0&&s->attached_pic.size<=8*1024*1024) {
                info->artwork=malloc((size_t)s->attached_pic.size);
                if(info->artwork){memcpy(info->artwork,s->attached_pic.data,(size_t)s->attached_pic.size);info->artworkLength=(size_t)s->attached_pic.size;}
            }
        } else if(!info->width && s->codecpar->width>0 && s->codecpar->height>0) {
            info->width=(uint32_t)s->codecpar->width;info->height=(uint32_t)s->codecpar->height;
        }
    }
    close_input(&input);
    return 0;
}
int TKPFileMediaVideoPreview(int descriptor,uint32_t maxWidth,uint32_t maxHeight,
                             uint8_t **rgb,uint32_t *width,uint32_t *height) {
    if(!rgb||!width||!height||!maxWidth||!maxHeight||maxWidth>2048||maxHeight>2048)return -1;
    FileInput input;
    if(open_input(&input,descriptor)<0)return -1;
    const AVCodec *decoder=NULL;
    int index=av_find_best_stream(input.format,AVMEDIA_TYPE_VIDEO,-1,-1,&decoder,0);
    AVCodecContext *codec=NULL; AVFrame *frame=NULL; AVPacket *packet=NULL;
    struct SwsContext *scale=NULL; uint8_t *output=NULL; int result=-1;
    if(index<0||!decoder)goto done;
    AVStream *stream=input.format->streams[index];
    codec=avcodec_alloc_context3(decoder);
    if(!codec||avcodec_parameters_to_context(codec,stream->codecpar)<0)goto done;
    codec->max_pixels=16000000;
    codec->thread_count=1;
    if(avcodec_open2(codec,decoder,NULL)<0)goto done;
    frame=av_frame_alloc();packet=av_packet_alloc();if(!frame||!packet)goto done;
    bool found=false;
    if(stream->disposition&AV_DISPOSITION_ATTACHED_PIC) {
        if(avcodec_send_packet(codec,&stream->attached_pic)>=0&&avcodec_receive_frame(codec,frame)>=0)found=true;
    } else for(int i=0;i<512&&!interrupted(&input);i++) {
        if(av_read_frame(input.format,packet)<0) {
            if(avcodec_send_packet(codec,NULL)>=0&&avcodec_receive_frame(codec,frame)>=0)found=true;
            break;
        }
        if(packet->stream_index==index&&avcodec_send_packet(codec,packet)>=0&&avcodec_receive_frame(codec,frame)>=0)found=true;
        av_packet_unref(packet);if(found)break;
    }
    if(!found||frame->width<=0||frame->height<=0||(int64_t)frame->width*frame->height>16000000)goto done;
    uint32_t w=(uint32_t)frame->width,h=(uint32_t)frame->height;
    if(w>maxWidth){h=(uint32_t)((uint64_t)h*maxWidth/w);w=maxWidth;}
    if(h>maxHeight){w=(uint32_t)((uint64_t)w*maxHeight/h);h=maxHeight;}
    if(!w)w=1;if(!h)h=1;
    size_t stride=((size_t)w*3+31)&~(size_t)31;
    output=calloc((size_t)h,stride);
    if(!output)goto done;
    scale=sws_getContext(frame->width,frame->height,(enum AVPixelFormat)frame->format,(int)w,(int)h,AV_PIX_FMT_RGB24,SWS_BILINEAR,NULL,NULL,NULL);
    if(!scale)goto done;
    uint8_t *dest[]={output,NULL,NULL,NULL};int lines[]={(int)stride,0,0,0};
    if(sws_scale(scale,(const uint8_t *const *)frame->data,frame->linesize,0,frame->height,dest,lines)!=(int)h)goto done;
    if(stride!=(size_t)w*3)for(uint32_t y=1;y<h;y++)memmove(output+(size_t)y*w*3,output+(size_t)y*stride,(size_t)w*3);
    *rgb=output;output=NULL;*width=w;*height=h;result=0;
done:
    free(output);sws_freeContext(scale);av_packet_free(&packet);av_frame_free(&frame);avcodec_free_context(&codec);close_input(&input);return result;
}
#else
int TKPFileMediaProbe(int descriptor,TKPFileMediaInfo *info){(void)descriptor;(void)info;return 1;}
int TKPFileMediaVideoPreview(int descriptor,uint32_t maxWidth,uint32_t maxHeight,
                             uint8_t **rgb,uint32_t *width,uint32_t *height){
    (void)descriptor;(void)maxWidth;(void)maxHeight;(void)rgb;(void)width;(void)height;return 1;
}
#endif

#include "TKPFileMedia.h"
#ifdef TKP_MEDIA_TAGS
#include <taglib/tag_c.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

int TKPFileMediaWriteTags(int descriptor,const char *mime,uint32_t fields,const char *title,
                         const char *artist,const char *album,const char *genre,uint32_t track) {
    if(!mime || (fields & ~(1u|2u|4u|16u|128u)))return 1;
    TagLib_File_Type type;
    if(!strcmp(mime,"audio/mpeg"))type=TagLib_File_MPEG;
    else if(!strcmp(mime,"audio/flac"))type=TagLib_File_FLAC;
    else if(!strcmp(mime,"audio/ogg"))type=TagLib_File_OggVorbis;
    else if(!strcmp(mime,"audio/mp4"))type=TagLib_File_MP4;
    else if(!strcmp(mime,"audio/wav"))type=TagLib_File_WAV;
    else if(!strcmp(mime,"audio/aiff"))type=TagLib_File_AIFF;
    else return 1;
    char path[64];
#ifdef __linux__
    snprintf(path,sizeof path,"/proc/self/fd/%d",descriptor);
#else
    snprintf(path,sizeof path,"/dev/fd/%d",descriptor);
#endif
    TagLib_File *file=taglib_file_new_type(path,type);
    if(!file||!taglib_file_is_valid(file)){if(file)taglib_file_free(file);return -1;}
    TagLib_Tag *tag=taglib_file_tag(file);
    if(!tag){taglib_file_free(file);return -1;}
    if(fields&1u)taglib_tag_set_title(tag,title?title:"");
    if(fields&2u)taglib_tag_set_artist(tag,artist?artist:"");
    if(fields&4u)taglib_tag_set_album(tag,album?album:"");
    if(fields&16u)taglib_tag_set_genre(tag,genre?genre:"");
    if(fields&128u)taglib_tag_set_track(tag,track);
    int success=taglib_file_save(file);
    taglib_file_free(file);
    return success?0:-1;
}
#else
int TKPFileMediaWriteTags(int descriptor,const char *mime,uint32_t fields,const char *title,
                         const char *artist,const char *album,const char *genre,uint32_t track){
    (void)descriptor;(void)mime;(void)fields;(void)title;(void)artist;(void)album;(void)genre;(void)track;return 1;
}
#endif

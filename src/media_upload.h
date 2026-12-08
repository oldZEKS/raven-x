#ifndef RAVENX_MEDIA_UPLOAD_H
#define RAVENX_MEDIA_UPLOAD_H

#include "graphql.h"
#include <stdbool.h>

typedef struct XMediaUploadResult {
    char media_id[32];
    int  http_status;
    bool ok;
} XMediaUploadResult;

/*
 * Uploads an image/GIF/video through X's media pipeline
 * (INIT -> APPEND -> FINALIZE, with STATUS polling for video) and returns
 * the media_id_string to attach to CreateTweet.
 */
bool x_media_upload_file(XHttpClient *http, const XSession *session, const XGraphQLConfig *cfg,
                         const char *file_path, XMediaUploadResult *out);

#endif /* RAVENX_MEDIA_UPLOAD_H */

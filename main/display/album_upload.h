#ifndef ALBUM_UPLOAD_H
#define ALBUM_UPLOAD_H

#include <string>

// Wi-Fi photo manager for the album: runs a small HTTP server on port 8080 so
// a phone or PC browser on the same network can upload cropped square photos
// and delete / reorder the ones already on the board.
//
// Start() uses the board's existing station connection (the Wi-Fi xiaozhi is
// paired to). If the station is not connected there is no server: the album
// shows "未连接网络，请先配网" instead of taking the radio away from xiaozhi's
// own connection logic.
class AlbumUpload {
public:
    static AlbumUpload& GetInstance();

    // Starts the server (idempotent). On success writes the browser URL to
    // *url and returns true; returns false when no network is available or the
    // HTTP server could not start.
    bool Start(std::string* url);
    void Stop();
    bool IsRunning() const { return server_ != nullptr; }

    static constexpr int kPort = 8080;

private:
    AlbumUpload() = default;
    AlbumUpload(const AlbumUpload&) = delete;
    AlbumUpload& operator=(const AlbumUpload&) = delete;

    void* server_ = nullptr;  // httpd_handle_t
    std::string url_;
};

#endif  // ALBUM_UPLOAD_H

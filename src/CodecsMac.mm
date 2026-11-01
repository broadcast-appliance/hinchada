// ============================================================================
// src/CodecsMac.mm — codecs de video de macOS
//
// La libwebrtc que usamos (Shiguredo) viene sin OpenH264: con las fábricas de
// plantilla solo hay VP8/VP9/AV1. En macOS el SDK de Objective-C suma H.264 por
// VideoToolbox (en el hardware de la Mac), como Safari: así se puede publicar
// H.264 si el servidor o el perfil lo piden.
// ============================================================================
#include "CodecsMac.hpp"

#import "components/video_codec/RTCDefaultVideoDecoderFactory.h"
#import "components/video_codec/RTCDefaultVideoEncoderFactory.h"
#include "sdk/objc/native/api/video_decoder_factory.h"
#include "sdk/objc/native/api/video_encoder_factory.h"

namespace hinchada {

std::unique_ptr<webrtc::VideoEncoderFactory> codificadoresMac() {
    return webrtc::ObjCToNativeVideoEncoderFactory([[RTCDefaultVideoEncoderFactory alloc] init]);
}

std::unique_ptr<webrtc::VideoDecoderFactory> decodificadoresMac() {
    return webrtc::ObjCToNativeVideoDecoderFactory([[RTCDefaultVideoDecoderFactory alloc] init]);
}

} // namespace hinchada

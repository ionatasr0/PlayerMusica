cmake_minimum_required(VERSION 3.22.1)
project(playermusica LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(pmengine SHARED
    engine/DecoderFactory.cpp
    engine/Engine.cpp
    engine/Resampler.cpp
    decoders/WavDecoder.cpp
    decoders/FlacDecoder.cpp
    decoders/Mp3Decoder.cpp
    decoders/Mp4Demuxer.cpp
    decoders/AacCore.cpp
    decoders/AacDecoder.cpp
    decoders/AacSbr.cpp
    decoders/AacPs.cpp
    decoders/OggDemuxer.cpp
    decoders/VorbisDecoder.cpp
    decoders/OggAudioDecoder.cpp
    decoders/MatroskaDemuxer.cpp
    decoders/OpusDecoder.cpp
    decoders/AsfDemuxer.cpp
    decoders/WmaDecoder.cpp
    decoders/WmaLossless.cpp
    decoders/ApeDecoder.cpp
    decoders/AlacDecoder.cpp
    decoders/opus/Celt.cpp
    decoders/opus/Silk.cpp
    decoders/opus/OpusStream.cpp
    dsp/Mdct.cpp
    output/AAudioOutput.cpp
    output/OpenSLOutput.cpp
    jni/jni_bridge.cpp)

target_compile_options(pmengine PRIVATE -O3 -ffast-math -fno-finite-math-only -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(pmengine aaudio OpenSLES log)
# APK menor: remove símbolos não exportados
target_link_options(pmengine PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL)

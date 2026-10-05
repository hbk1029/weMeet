#pragma once

#define WEMEET_STRINGIFY_IMPL(value) #value
#define WEMEET_STRINGIFY(value) WEMEET_STRINGIFY_IMPL(value)

#ifndef WEMEET_GIT_COMMIT
#define WEMEET_GIT_COMMIT unknown
#endif

namespace WeMeetVersion {
static const char* const AppVersion = "0.1.0";
static const char* const GitCommit = WEMEET_STRINGIFY(WEMEET_GIT_COMMIT);
static const char* const BuildTime = __DATE__ " " __TIME__;
static const int ProtocolVersion = 1;
}

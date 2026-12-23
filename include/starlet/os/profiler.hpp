#pragma once

namespace starlet::os {

// Environment variables, where <P> is prefix:
//   <P>_PROFILE=<Hz>           sample the threads using CPU time
//   <P>_PROFILE_WALL           sample every thread instead, blocked ones included
//   <P>_PROFILE_THREADS=a,b    with _WALL, only threads whose names start so; "guest" selects the
//                              guest CPU thread
//   <P>_PROFILE_FROM=<s>       drop samples before that time
//   <P>_FRAME_STATS            print a histogram of presentation intervals every 10 s
void start_profiler(const char* prefix);
// Writes <capture_dir>/profile.txt. Call on the exit paths; does nothing when not profiling.
void write_profile(const char* capture_dir);
// Call where frames present.
void profile_frame();

}

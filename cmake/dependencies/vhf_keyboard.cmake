# Match the signed VHF 0.1.0.92 driver in Vibeshine 2.18.9.
include(FetchContent)
FetchContent_Declare(lvg
  GIT_REPOSITORY https://github.com/Nonary/libvirtualgamepad.git
  GIT_TAG 5a3e4d222dd0b87556d4c564eb58b450ab579fb0
  SOURCE_SUBDIR client)
FetchContent_MakeAvailable(lvg)

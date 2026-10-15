# link-models.cmake — put a `models` directory next to the built executable.
#
# Called from a POST_BUILD step with OLAS_MODELS_SRC and OLAS_MODELS_DST set.
#
# Why this is a script rather than an inline `cmd /c mklink /J`:
#
#   * cmd.exe does not accept forward slashes in a path. CMake writes paths
#     with forward slashes (`C:/Olas-Win/models`), so cmd read the `/O` of
#     `/Olas-Win` as a switch and failed the whole build with
#     `Invalid switch - "Olas-Win"`. Here the paths arrive as CMake variables
#     and TO_NATIVE_PATH turns them into backslashes before cmd ever sees them.
#
#   * Both paths need converting, not just the source: the destination comes
#     from `$<TARGET_FILE_DIR:olas_win>`, which is forward-slashed too.
#
# A junction (mklink /J) is used rather than a symbolic link because junctions
# need neither Administrator rights nor Developer Mode, and this has to work
# on an ordinary unelevated machine.
#
# The whole thing is best-effort: a build that cannot link the models is still
# a build. The failure is reported and swallowed, because a missing junction
# is recoverable (run the exe from the repo root, or copy models\ by hand)
# while a failed build is not.

if(NOT DEFINED OLAS_MODELS_SRC OR NOT DEFINED OLAS_MODELS_DST)
    message(FATAL_ERROR "link-models.cmake needs OLAS_MODELS_SRC and OLAS_MODELS_DST")
endif()

# Already linked (or a real directory placed by hand): leave it alone. mklink
# fails if the name exists, and this runs on every build.
if(EXISTS "${OLAS_MODELS_DST}")
    return()
endif()

# Nothing to link to. A checkout that has not run setup.ps1 has no models\,
# and a junction pointing at nothing would be worse than no junction.
if(NOT EXISTS "${OLAS_MODELS_SRC}")
    message(STATUS "link-models: ${OLAS_MODELS_SRC} does not exist; skipped")
    return()
endif()

file(TO_NATIVE_PATH "${OLAS_MODELS_SRC}" _src_native)
file(TO_NATIVE_PATH "${OLAS_MODELS_DST}" _dst_native)

execute_process(
    COMMAND cmd /c mklink /J "${_dst_native}" "${_src_native}"
    RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _out
    ERROR_VARIABLE  _err)

if(NOT _rc EQUAL 0)
    # Common causes: the drive does not support junctions (a network or
    # FAT-formatted build directory), or the destination is on a different
    # volume and mklink cannot cross. Neither should fail the build.
    message(STATUS "link-models: could not link ${_dst_native} -> ${_src_native}")
    message(STATUS "link-models: ${_err}")
    message(STATUS "link-models: run olas_win.exe from the project root instead, "
                   "or copy models\\ next to it by hand")
else()
    message(STATUS "link-models: ${_dst_native} -> ${_src_native}")
endif()

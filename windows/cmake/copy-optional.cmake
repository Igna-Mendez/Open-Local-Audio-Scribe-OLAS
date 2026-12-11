# copy-optional.cmake — copy one file into the distribution folder if it exists.
#
# Called from the `dist` target with OPTIONAL_FILE and DIST_DIR set.
#
# This exists because the release notes and the changelog are per-release
# artefacts: a source checkout between releases legitimately has no
# PATCHNOTES-2.0.md, and `dist` should still produce a runnable folder. A missing
# optional file is a STATUS line, not a configure-time error, so the target never
# fails for something the user cannot fix without inventing a document.
#
# Contrast with copy-models.cmake, which warns loudly: without the models the
# package builds but cannot transcribe, and that is worth saying. Without a
# changelog the package is unchanged.

if(NOT DEFINED OPTIONAL_FILE OR NOT DEFINED DIST_DIR)
    message(FATAL_ERROR "copy-optional.cmake needs OPTIONAL_FILE and DIST_DIR")
endif()

if(NOT EXISTS "${OPTIONAL_FILE}")
    message(STATUS "skipping (not present): ${OPTIONAL_FILE}")
    return()
endif()

get_filename_component(_name "${OPTIONAL_FILE}" NAME)
file(COPY "${OPTIONAL_FILE}" DESTINATION "${DIST_DIR}")
message(STATUS "bundled: ${_name}")

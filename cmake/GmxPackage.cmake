# Run with cmake -P: writes a package's manifest (src/update/update_files.h) and zips the package as it's installed.
#   PACKAGE_DIR  the package, laid out from the install's root
#   KIND         win64-client, win64-dedicated or linux64-dedicated
#   RELEASE      YYYYMMDDRR, or 0 for a dev build
#   UPDATER_DIR  where the install keeps the updater, from its root ("" for the root itself)
#   ZIP          the zip to write

if(UPDATER_DIR)
	set(manifest "${UPDATER_DIR}/gmx_manifest.txt")
else()
	set(manifest "gmx_manifest.txt")
endif()

file(GLOB_RECURSE files RELATIVE "${PACKAGE_DIR}" "${PACKAGE_DIR}/*")
list(REMOVE_ITEM files "${manifest}")
list(SORT files)

set(text "gmx-manifest 1\nrelease ${RELEASE}\nkind ${KIND}\n")
foreach(file IN LISTS files)
	string(APPEND text "file ${file}\n")
endforeach()
file(WRITE "${PACKAGE_DIR}/${manifest}" "${text}")

file(REMOVE "${ZIP}")
list(APPEND files "${manifest}")
execute_process(
	COMMAND ${CMAKE_COMMAND} -E tar cf "${ZIP}" --format=zip -- ${files}
	WORKING_DIRECTORY "${PACKAGE_DIR}"
	RESULT_VARIABLE result
)
if(NOT result EQUAL 0)
	message(FATAL_ERROR "couldn't zip ${PACKAGE_DIR}")
endif()

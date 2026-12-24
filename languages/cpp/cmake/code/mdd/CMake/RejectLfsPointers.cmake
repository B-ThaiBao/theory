# FD-8173 | CPack pre-build script (CPACK_PRE_BUILD_SCRIPTS). CPack runs it after installing the
# package contents into its staging directory and before writing the package, so a package that
# would carry a Git LFS pointer instead of a real file is never produced. filetype_7z/ (the File
# Type and Archive engines MDD hands to MD Core), dependencies/ (the OS debs) and the OESIS
# libraries all come from LFS-tracked files of fs.
execute_process(
    COMMAND bash "${CPACK_MDD_CHECK_LFS_MATERIALIZED}" "${CPACK_TEMPORARY_DIRECTORY}"
    RESULT_VARIABLE lfs_check_result)
if(NOT lfs_check_result EQUAL 0)
    message(FATAL_ERROR "refusing to write the ${CPACK_GENERATOR} package: its contents are not all real files (see above)")
endif()

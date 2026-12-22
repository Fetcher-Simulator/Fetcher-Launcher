# Miniz 3.0.2 hardcodes shared compiler PDBs. Let the parent CMake
# configuration select debug information instead.
file(READ "CMakeLists.txt" source)
set(old "/W3 /Zi /permissive-")
set(new "/W3 /permissive-")
if(source MATCHES "/W3 /Zi /permissive-")
    string(REPLACE "${old}" "${new}" source "${source}")
    file(WRITE "CMakeLists.txt" "${source}")
elseif(NOT source MATCHES "/W3 /permissive-")
    message(FATAL_ERROR "Unexpected Miniz compiler flags; review patch")
endif()

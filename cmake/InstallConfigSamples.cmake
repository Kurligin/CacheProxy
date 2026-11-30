# Выполняется при cmake --install: кладёт образцы proxy.conf и blacklist.txt в /etc/cacheproxy,
# но не перезаписывает уже существующие файлы (SRS 2.8, комплект поставки).
# CACHEPROXY_SOURCE_DIR задаётся в CMakeLists.txt перед вызовом этого сценария.

set(_dest "$ENV{DESTDIR}/etc/cacheproxy")
foreach(_name proxy.conf blacklist.txt)
    if(EXISTS "${_dest}/${_name}")
        message(STATUS "Keeping existing: ${_dest}/${_name}")
    else()
        file(INSTALL "${CACHEPROXY_SOURCE_DIR}/config/${_name}"
             DESTINATION "${_dest}"
             FILE_PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ)
    endif()
endforeach()

# Выполняется при cmake --install: кладёт образцы proxy.conf и blacklist.txt в /etc/cacheproxy,
# но не перезаписывает уже существующие файлы (SRS 2.8, комплект поставки).
# CACHEPROXY_SOURCE_DIR задаётся в CMakeLists.txt перед вызовом этого сценария.

# file(INSTALL) сам добавляет DESTDIR к абсолютному пути, поэтому DESTDIR нужен только для
# проверки существования файла (иначе при DESTDIR=stage файлы попадали в stage/stage/...).
set(_dest "/etc/cacheproxy")
foreach(_name proxy.conf blacklist.txt)
    if(EXISTS "$ENV{DESTDIR}${_dest}/${_name}")
        message(STATUS "Keeping existing: $ENV{DESTDIR}${_dest}/${_name}")
    else()
        file(INSTALL "${CACHEPROXY_SOURCE_DIR}/config/${_name}"
             DESTINATION "${_dest}"
             FILE_PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ)
    endif()
endforeach()

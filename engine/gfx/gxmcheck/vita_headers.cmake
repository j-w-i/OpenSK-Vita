# VitaSDK's open headers (github.com/vitasdk/vita-headers): the types and constants of SceGxm the renderer is written
# against. Fetched into the build folder, never committed; a VitaSDK on this machine is used when it has the same files.
# OSK_VITA_HEADERS=/path/to/include uses a folder as it is.
set(_vh_commit e37621bf80f5140b567c96782f8dc369e1108e0f)
set(_vh_files
  psp2/display.h 22fc391ce00dab809e84ab5a6ebd96daf1ff4f9c2111a0aeb28fc701b80abb33
  psp2/gxm.h 80b0b9dce238b8570fdd964e04d3c276d0f62e0ba293033c01c5a299ee0d296b
  psp2/io/fcntl.h 11a0e01fb3573fae04e4338760662ad3e415c83ae6cedd866ecd5e16dd51832f
  psp2/io/stat.h c36eaafb53cd388cddacbf454929b52be7d6ea2a15b88ac0299b97d8b22970d1
  psp2/kernel/clib.h a2ef45522b11a9ef2e4b3fc22e25d8389d03c891bb8fbc5fc843987ffa004340
  psp2/kernel/cpu.h 6c00421e9a991e2e2960e5a79d448b80ba2df49b7e9d58bb0bed15a1ec091885
  psp2/kernel/processmgr.h 9669ec1e2c42810c9d9f06313bf457d192998a883e6ac87dcc07c0e0adf62db1
  psp2/kernel/sysmem.h b22b85102c81ee3a407cfdd211fa5908a9fe716d730487156b4217880610342a
  psp2/kernel/threadmgr.h 39595fffc2a4b38d5ab4c72ff941065c923a5f2a2fa8b458afe7b77fe042a44a
  psp2/kernel/threadmgr/callback.h d1031c4c028b4431adc6995b030a46a499a2fca311ccf5bb86235248c90208bd
  psp2/kernel/threadmgr/cond.h a05f530e2211223c599e3bddc8d0d3362dc911368df6ce81c40578a0c1d48227
  psp2/kernel/threadmgr/eventflag.h eb3d3e1f8092e95116d33f175ab05b6b09224edd50bde569014e0061e5d155a8
  psp2/kernel/threadmgr/lw_cond.h 008115ab8df5c6967dab25785c28c3ce3c7fa4c71acbffd7f2ca63fb6a2e37ef
  psp2/kernel/threadmgr/lw_mutex.h f4be06eca118badffb6f40bb5f055e03f50048f8e875c47e5da09cd817611793
  psp2/kernel/threadmgr/msgpipe.h 9cf456713bfb91344a70d8541a57b92513558bd1531ef3ca5e642035eea75418
  psp2/kernel/threadmgr/mutex.h 3f2961fa4f75c18a11651bc28e831b14117f57a7fee9767aeddc4bd7dad8ff20
  psp2/kernel/threadmgr/rwlock.h a6559db12ac8cc2a0d38a8ae2b2d15550c2078f4c736092d42993e891f81307d
  psp2/kernel/threadmgr/semaphore.h f97b95d6e6e9e1216b00aa36a0a429cf6d938fb3106429379550d0728f6ed344
  psp2/kernel/threadmgr/signal.h 86ddb4fafbe93f4cdea357e2ee939cb13d61fd1bed048a4507f0b17e99c82fcd
  psp2/kernel/threadmgr/thread.h 6fc9f94ff7da75e12782095b67732c7e30e3f948e1f73c5ddc26ed501f165aa7
  psp2/kernel/threadmgr/vfp.h 833b6da2842aba76f3bd9193f6e4519c36f4b6e7efe15c6b3c422456efdfb2e7
  psp2/types.h 6b2ed0a9d0e0e939946fed1772166db368cc003525bf268556f7df331ae89eac
  psp2common/display.h 6af4218d2bc09d333753a66fd2a598e3dd00d609b603013d404f1c5b268ccd7b
  psp2common/kernel/iofilemgr.h 6a48ff922058066417db9fee32543c7853c40a9d152a0865805d0d42740f73fc
  psp2common/kernel/processmgr.h fe9ebfe2f1129ef26b60ad6f4a064be70b7552fb6a15f321744b18a22f2bba9b
  psp2common/kernel/sysmem.h d9d445f37a9d885172536195e73e95da51799088a614698483a0da35155e43fa
  psp2common/kernel/threadmgr.h 9abc4e8ca21d72990591a45f16264106e7c0924c438cc30809792aa22b76594f
  psp2common/types.h de9debcac9f5f0b9031ed7120fae3a405d3f047d49803a3d243ce9a290ec1b45
  vitasdk/build_utils.h e5214a93d37c4e434603a395669f6f295995bb1cb2ca09dd43c7e59a64debdcb)

function(osk_vita_headers out)
  if(OSK_VITA_HEADERS)
    set(${out} ${OSK_VITA_HEADERS} PARENT_SCOPE)
    return()
  endif()
  set(dir ${CMAKE_BINARY_DIR}/vita-headers)
  set(sdk $ENV{VITASDK})
  if(NOT sdk)
    set(sdk $ENV{HOME}/vitasdk)
  endif()
  list(LENGTH _vh_files n)
  math(EXPR last "${n} - 1")
  foreach(i RANGE 0 ${last} 2)
    math(EXPR j "${i} + 1")
    list(GET _vh_files ${i} f)
    list(GET _vh_files ${j} want)
    foreach(have ${dir}/${f} ${sdk}/arm-vita-eabi/include/${f})
      if(EXISTS ${have})
        file(SHA256 ${have} got)
        if(got STREQUAL want)
          if(NOT have STREQUAL "${dir}/${f}")
            configure_file(${have} ${dir}/${f} COPYONLY)
          endif()
          break()
        endif()
      endif()
      set(got "")
    endforeach()
    if(NOT got STREQUAL want)
      file(DOWNLOAD https://raw.githubusercontent.com/vitasdk/vita-headers/${_vh_commit}/include/${f} ${dir}/${f}
        EXPECTED_HASH SHA256=${want} TLS_VERIFY ON STATUS st)
      list(GET st 0 code)
      if(code)
        message(FATAL_ERROR "OSK_GXMCHECK: cannot fetch ${f} (${st}). Set OSK_VITA_HEADERS to a VitaSDK include folder.")
      endif()
    endif()
  endforeach()
  set(${out} ${dir} PARENT_SCOPE)
endfunction()

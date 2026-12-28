# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The export manifest, written at configure by tools/manifest/genmanifest.py. Every value
# Kconfig resolves it reads from .config; this file hands it, as JSON, only what the build graph
# alone knows. Its schema is the host tool's (tools/compose/kickos_compose/manifest.py).

# The layout version of the table a composition is emitted as. Declared on this side, which
# exports it; the table's C header takes it from here, through the generated
# <kickos/sys/table_version.h>.
set(KICKOS_TABLE_VERSION 10)

# Writes <export_dir>/manifest.yaml, and copies the board's chip and board files to
# <export_dir>/platform/<chip>/ and its default composition to <export_dir>/boards/<board>/, so
# the manifest names them by the same relative path in the build tree and in the installed
# package.
function(kickos_export_manifest export_dir)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  _kickos_json_quote("${PROJECT_BINARY_DIR}/generated/.config" _config)

  # The chip file's region rule. Left out on the sim, whose granule genmanifest.py reads from the
  # host.
  set(_seams "{}")
  if(DEFINED KICKOS_CHIP_REGION_GRANULE)
    get_property(_g GLOBAL PROPERTY KICKOS_NO_UNIT_GRANULE)
    if("${_g}" STREQUAL "")
      include("${PROJECT_SOURCE_DIR}/cmake/boot_arena.cmake")
      kickos_ram_region_rule("${KICKOS_CHIP_REGION_GRANULE}" "${KICKOS_CHIP_REGION_POW2}" _none)
      get_property(_g GLOBAL PROPERTY KICKOS_NO_UNIT_GRANULE)
    endif()
    string(CONCAT _seams "{\"min_region\": ${KICKOS_CHIP_REGION_GRANULE}, "
           "\"region_pow2\": ${KICKOS_CHIP_REGION_POW2}, \"no_unit_granule\": ${_g}}")
  endif()

  set(_amp "null")
  if(KICKOS_AMP_NODE)
    string(REPLACE "," ";" _nodes "${KICKOS_AMP_PORT_NODE_INIT}")
    string(REPLACE "," ";" _ports "${KICKOS_AMP_PORT_PORT_INIT}")
    set(_pairs "")
    foreach(_node _port IN ZIP_LISTS _nodes _ports)
      list(APPEND _pairs "[${_node}, ${_port}]")
    endforeach()
    _kickos_json_array(_jports ${_pairs})
    # Each node's slice size in node order, empty where the nodes share one image.
    set(_amp "{\"node\": ${KICKOS_AMP_SELF_NODE}, \"ports\": ${_jports}, \"slices\": [${KICKOS_AMP_SLICE_LIST}]}")
  endif()

  set(_exported "${export_dir}/platform/${KICKOS_CHIP}/chip.yaml"
                "${export_dir}/platform/${KICKOS_CHIP}/${KICKOS_BOARD}.yaml"
                "${export_dir}/boards/${KICKOS_BOARD}/composition.yaml")
  file(GLOB_RECURSE _stale "${export_dir}/platform/*" "${export_dir}/boards/*")
  list(REMOVE_ITEM _stale ${_exported})
  if(_stale)
    file(REMOVE ${_stale})
  endif()
  set(_platform "${PROJECT_SOURCE_DIR}/platform/${KICKOS_CHIP}")
  foreach(_file chip.yaml "${KICKOS_BOARD}.yaml")
    configure_file("${_platform}/${_file}" "${export_dir}/platform/${KICKOS_CHIP}/${_file}" COPYONLY)
  endforeach()
  _kickos_json_quote("platform/${KICKOS_CHIP}/chip.yaml" _qchip)
  _kickos_json_quote("platform/${KICKOS_CHIP}/${KICKOS_BOARD}.yaml" _qboard)
  set(_descriptions "{\"chip\": ${_qchip}, \"board\": ${_qboard}}")

  set(_composition "boards/${KICKOS_BOARD}/composition.yaml")
  configure_file("${PROJECT_SOURCE_DIR}/${_composition}" "${export_dir}/${_composition}" COPYONLY)
  _kickos_json_quote("${_composition}" _default)

  set(_drivers "")
  get_property(_catalogue GLOBAL PROPERTY KICKOS_DRIVER_CATALOGUE)
  foreach(_name IN LISTS _catalogue)
    get_target_property(_entry kickos_${_name} KICKOS_DRIVER_CATALOGUE_ENTRY)
    kickos_driver_clients_exist(${_name} "${_entry}")
    _kickos_json_quote("${_name}" _qname)
    list(APPEND _drivers "${_qname}: ${_entry}")
  endforeach()
  # The apps' own drivers, which only manifest_local.yaml lists.
  set(_drivers_local ${_drivers})
  get_property(_local_catalogue GLOBAL PROPERTY KICKOS_LOCAL_DRIVER_CATALOGUE)
  foreach(_name IN LISTS _local_catalogue)
    get_target_property(_entry kickos_${_name} KICKOS_DRIVER_CATALOGUE_ENTRY)
    kickos_driver_clients_exist(${_name} "${_entry}")
    _kickos_json_quote("${_name}" _qname)
    list(APPEND _drivers_local "${_qname}: ${_entry}")
  endforeach()
  list(JOIN _drivers ", " _drivers)
  list(JOIN _drivers_local ", " _drivers_local)

  # Root's region set holds KICKOS_MPU_MAX_REGIONS (cmake/mpu_geometry.cmake). Its static regions
  # and its stack are seated at boot, its domain bringing none, and the init self-grants into the
  # rest.
  if(NOT KICKOS_MPU_MAX_REGIONS MATCHES "^[0-9]+$")
    message(FATAL_ERROR "KickOS: no KICKOS_MPU_MAX_REGIONS; cmake/mpu_geometry.cmake declares it")
  endif()
  get_property(_root_statics GLOBAL PROPERTY KICKOS_ROOT_STATIC_REGIONS)
  if("${_root_statics}" STREQUAL "")
    set(_root_statics 0)
  endif()
  math(EXPR _free_regions "${KICKOS_MPU_MAX_REGIONS} - ${_root_statics} - 1")

  set(_stride "\"none\"")
  if(NOT "${KICKOS_STACK_STRIDE}" STREQUAL "")
    set(_stride ${KICKOS_STACK_STRIDE})
  endif()
  # Each pool's type ceiling (cmake/pool_geometry.cmake), which the composer refuses a sum of
  # budgets past.
  string(CONCAT _ceilings "{\"threads\": ${KICKOS_THREAD_SLOT_CEILING}, "
         "\"tasks\": ${KICKOS_TASK_SLOT_CEILING}, \"domains\": ${KICKOS_SLOT_POOL_CEILING}, "
         "\"endpoints\": ${KICKOS_SLOT_POOL_CEILING}, \"notifies\": ${KICKOS_SLOT_POOL_CEILING}, "
         "\"irq_bindings\": ${KICKOS_IRQ_BINDING_CEILING}, "
         "\"frame_runs\": ${KICKOS_SLOT_POOL_CEILING}, \"ram_owners\": ${KICKOS_SLOT_POOL_CEILING}}")
  set(_facts "{\"config\": ${_config}, \"abi\": {\"table\": ${KICKOS_TABLE_VERSION}, \"cap_reserved\": ${KICKOS_CAP_FIRST_DYNAMIC}, \"cap_chunk\": ${KICKOS_CAP_CHUNK_TARGET}, \"cap_width_max\": ${KICKOS_CAP_WIDTH_MAX}, \"symbol_prefix\": \"${KICKOS_C_SYMBOL_PREFIX}\"}, \
\"seams\": ${_seams}, \"amp\": ${_amp}, \"fault_isolation\": ${KICKOS_FAULT_ISOLATION}, \
\"priority\": [${KICKOS_PRIO_MIN}, ${KICKOS_PRIO_MAX}], \"stack_align\": ${KICKOS_STACK_ALIGN}, \"stack_stride\": ${_stride}, \
\"init\": {\"status_record_size\": ${KICKOS_INIT_STATUS_RECORD_SIZE}, \
\"private_record_size\": ${KICKOS_INIT_PRIVATE_RECORD_SIZE}, \"free_regions\": ${_free_regions}}, \
\"ceilings\": ${_ceilings}, \"descriptions\": ${_descriptions}, \"default\": ${_default}, \"drivers\": {${_drivers}}}")
  string(JSON _kind ERROR_VARIABLE _bad TYPE "${_facts}")
  if(_bad)
    message(FATAL_ERROR "KickOS: the manifest's build facts are not JSON: ${_bad}\n${_facts}")
  endif()
  kickos_write_if_changed("${export_dir}/manifest.json" "${_facts}\n")
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/manifest/genmanifest.py"
            "${export_dir}/manifest.json" "${export_dir}/manifest.yaml"
    RESULT_VARIABLE _rc ERROR_VARIABLE _err)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "KickOS: the export manifest was not written:\n${_err}")
  endif()
  # Beside the manifest and never installed: the same facts and the local drivers as well.
  string(REPLACE "\"drivers\": {${_drivers}}}" "\"drivers\": {${_drivers_local}}}" _facts_local "${_facts}")
  kickos_write_if_changed("${export_dir}/manifest_local.json" "${_facts_local}\n")
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/manifest/genmanifest.py"
            "${export_dir}/manifest_local.json" "${export_dir}/manifest_local.yaml"
    RESULT_VARIABLE _rc ERROR_VARIABLE _err)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "KickOS: the local manifest was not written:\n${_err}")
  endif()
  set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
               "${PROJECT_SOURCE_DIR}/tools/manifest/genmanifest.py"
               "${PROJECT_SOURCE_DIR}/tools/compose/kickos_compose/manifest_fields.py"
               "${PROJECT_SOURCE_DIR}/user/include/kickos/sys/budget.h"
               "${PROJECT_SOURCE_DIR}/user/include/kickos/sys/rights.h")
endfunction()

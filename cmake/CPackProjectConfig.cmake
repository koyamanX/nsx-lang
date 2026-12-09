# SPDX-License-Identifier: Apache-2.0
if(CPACK_GENERATOR MATCHES "^(DEB|RPM)$")
  set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
endif()

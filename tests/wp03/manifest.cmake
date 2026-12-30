# SPDX-License-Identifier: GPL-2.0-or-later
# Generate a reference manifest independently of the probe under test.
# Project maintainer: EreCore (Dean Schroeder)
get_filename_component(directory "${PROGRAM}" DIRECTORY)
get_filename_component(name "${PROGRAM}" NAME)
file(SHA256 "${PROGRAM}" digest)
file(SIZE "${PROGRAM}" size)
file(WRITE "${directory}/manifest.sha256" "${digest}  ${size}  ${name}\n")

# desklink is the volume control in the Deskbar tray and the desklink
# command. kanso_port_program builds the module Deskbar loads as a tray
# add-on (instantiate_deskbar_item) and the desklink command beside it.
# Media kit is a static archive, not part of libbe. Link the archive
# file so its public interface kit is not pulled in beside libbe.
kanso_port_program(desklink
	NO_PACKAGE
	RDEFS desklink.rdef SpeakerBox.rdef
	LIBS $<TARGET_FILE:kanso_media> kanso_media_plugin)
if(TARGET desklink)
	add_dependencies(desklink kanso_media kanso_media_plugin)
endif()

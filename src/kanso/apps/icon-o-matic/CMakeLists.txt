kanso_port_program(Icon-O-Matic
    LIBS kanso_tracker_so kanso_translation_so
)

# Jamfile compiles libicon into the app with ICON_O_MATIC=1, so Icon and
# Shape are the global classes, not BPrivate::Icon inside libbe.
set(_icon_lib ${HAIKU_SOURCE_DIR}/src/libs/icon)
set(_icon_lib_sources
	${_icon_lib}/flat_icon/FlatIconFormat.cpp
	${_icon_lib}/flat_icon/FlatIconImporter.cpp
	${_icon_lib}/flat_icon/LittleEndianBuffer.cpp
	${_icon_lib}/flat_icon/PathCommandQueue.cpp
	${_icon_lib}/message/Defines.cpp
	${_icon_lib}/message/MessageImporter.cpp
	${_icon_lib}/shape/PathSourceShape.cpp
	${_icon_lib}/shape/ReferenceImage.cpp
	${_icon_lib}/shape/Shape.cpp
	${_icon_lib}/shape/VectorPath.cpp
	${_icon_lib}/style/GradientTransformable.cpp
	${_icon_lib}/style/Style.cpp
	${_icon_lib}/transformable/Transformable.cpp
	${_icon_lib}/transformer/AffineTransformer.cpp
	${_icon_lib}/transformer/CompoundStyleTransformer.cpp
	${_icon_lib}/transformer/ContourTransformer.cpp
	${_icon_lib}/transformer/PathSource.cpp
	${_icon_lib}/transformer/PerspectiveTransformer.cpp
	${_icon_lib}/transformer/StrokeTransformer.cpp
	${_icon_lib}/transformer/StyleTransformer.cpp
	${_icon_lib}/transformer/TransformerFactory.cpp
	${_icon_lib}/Icon.cpp
	${_icon_lib}/IconRenderer.cpp
)

# Upstream VectorPath.cpp uses FLT_MAX and does not include <cfloat>.
set_source_files_properties(${_icon_lib}/shape/VectorPath.cpp
	PROPERTIES COMPILE_OPTIONS "-include;cfloat")

# -iquote, not -I. Angle-bracket headers such as <List.h> and <ScrollView.h>
# must stay the kit headers. Quoted names such as "Icon.h" and "ScrollView.h"
# are the icon library and this app. -I of these directories makes
# <List.h> include generic/support/List.h, which then cannot see BList.
set(_icon_quote
	${_icon_lib}
	${_icon_lib}/flat_icon
	${_icon_lib}/generic
	${_icon_lib}/message
	${_icon_lib}/shape
	${_icon_lib}/style
	${_icon_lib}/transformable
	${_icon_lib}/transformer
	${CMAKE_CURRENT_SOURCE_DIR}
)
set(_icon_subs
	document document/savers
	generic generic/command generic/gui generic/gui/panel
	generic/gui/panel/color_picker
	generic/gui/scrollview generic/gui/stateview generic/listener
	generic/property generic/property/specific_properties
	generic/property/view generic/property/view/specific_properties
	generic/selection generic/support
	gui
	import_export import_export/bitmap import_export/flat_icon
	import_export/message import_export/styled_text import_export/svg
	shape shape/commands style transformable transformer
)
foreach(_sub IN LISTS _icon_subs)
	list(APPEND _icon_quote ${CMAKE_CURRENT_SOURCE_DIR}/${_sub})
endforeach()
foreach(_target kanso_port_Icon-O-Matic Icon-O-Matic)
	if(TARGET ${_target})
		target_include_directories(${_target} PRIVATE
			${HAIKU_SOURCE_DIR}/headers/libs/agg
			${HAIKU_SOURCE_DIR}/headers/libs/icon
			${HAIKU_SOURCE_DIR}/headers/private/shared)
		foreach(_dir IN LISTS _icon_quote)
			target_compile_options(${_target} PRIVATE "-iquote${_dir}")
		endforeach()
		target_compile_definitions(${_target} PRIVATE ICON_O_MATIC=1)
		target_sources(${_target} PRIVATE ${_icon_lib_sources})
	endif()
endforeach()
unset(_icon_subs)
unset(_icon_quote)
unset(_icon_lib)
unset(_icon_lib_sources)
unset(_sub)
unset(_dir)
unset(_target)

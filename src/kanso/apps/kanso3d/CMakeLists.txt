kanso_port_program(Kanso3d OUTPUT_NAME Kanso3d
	LIBS kanso_gl kanso_glu_so kanso_translation_so
	EXCLUDE VideoFileTexture.cpp)
# Kanso's Jamfile puts mesh/ and texture/ on SEARCH_SOURCE, so the sources
# include "StaticMesh.h" and "BitmapTexture.h" by bare name.
# VideoFileTexture is the only file that calls BMediaFile. The shipped
# scene is the bitmap-textured HAIKU letters, and the static media archive
# does not link: its plugin typeinfos live in libkanso_media_plugin.so.
if(TARGET Kanso3d)
	foreach(tgt Kanso3d kanso_port_Kanso3d)
		target_include_directories(${tgt} PRIVATE
			${CMAKE_CURRENT_SOURCE_DIR}/mesh
			${CMAKE_CURRENT_SOURCE_DIR}/texture)
	endforeach()
endif()

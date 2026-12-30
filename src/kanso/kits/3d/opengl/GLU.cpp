#include <GL/glu.h>

#include <math.h>

extern "C" void
gluPerspective(GLdouble fovy, GLdouble aspect, GLdouble zNear, GLdouble zFar)
{
	// Mesa libGLU's perspective matrix. aspect 0 would divide by zero.
	if (aspect == 0.0 || zNear == zFar)
		return;

	const double radians = fovy * 3.14159265358979323846 / 360.0;
	const double f = 1.0 / tan(radians);
	GLdouble m[16] = {
		f / aspect, 0, 0, 0,
		0, f, 0, 0,
		0, 0, (zFar + zNear) / (zNear - zFar), -1,
		0, 0, (2.0 * zFar * zNear) / (zNear - zFar), 0
	};
	glMultMatrixd(m);
}


extern "C" const GLubyte*
gluErrorString(GLenum error)
{
	switch (error) {
		case GL_NO_ERROR:
			return (const GLubyte*)"no error";
		case GL_INVALID_ENUM:
			return (const GLubyte*)"invalid enumerant";
		case GL_INVALID_VALUE:
			return (const GLubyte*)"invalid value";
		case GL_INVALID_OPERATION:
			return (const GLubyte*)"invalid operation";
		case GL_STACK_OVERFLOW:
			return (const GLubyte*)"stack overflow";
		case GL_STACK_UNDERFLOW:
			return (const GLubyte*)"stack underflow";
		case GL_OUT_OF_MEMORY:
			return (const GLubyte*)"out of memory";
		default:
			return (const GLubyte*)"unknown error";
	}
}

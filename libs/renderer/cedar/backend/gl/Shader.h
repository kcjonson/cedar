// Shader utility for loading and managing OpenGL shader programs, from GLSL text or
// from files in the shaders/ directory

#pragma once

#include <GL/glew.h>
#include <glm/glm.hpp>
#include <string>

namespace cedar { // NOLINT(readability-identifier-naming)

	class Shader {
	  public:
		Shader() = default;
		~Shader();

		// Delete copy constructor and assignment operator
		Shader(const Shader&) = delete;
		Shader& operator=(const Shader&) = delete;

		// Move constructor and assignment operator
		Shader(Shader&& other) noexcept;
		Shader& operator=(Shader&& other) noexcept;

		/**
		 * Load and compile shaders from files
		 * Files are loaded from the shaders/ directory relative to the executable
		 * @param vertexPath Vertex shader filename (e.g., "tile.vert")
		 * @param fragmentPath Fragment shader filename (e.g., "tile.frag")
		 * @return true if shaders were loaded and linked successfully
		 */
		bool LoadFromFile(const char* vertexPath, const char* fragmentPath);

		/**
		 * Compile and link a program from GLSL text, one string per stage, its includes
		 * already resolved
		 * @return true if both stages compiled and the program linked
		 */
		bool loadFromSource(const char* vertexSource, const char* fragmentSource);

		/**
		 * Activate this shader program for use
		 */
		void use() const;

		/**
		 * Deactivate shader program
		 */
		void unbind() const;

		/**
		 * Set a mat4 uniform
		 */
		void setUniform(const char* name, const glm::mat4& value) const;

		/**
		 * Set an int uniform (used for texture samplers)
		 */
		void setUniform(const char* name, int value) const;

		/**
		 * Set a float uniform
		 */
		void setUniform(const char* name, float value) const;

		/**
		 * Get the OpenGL program ID
		 */
		GLuint getProgram() const { return program; }

		/**
		 * Check if shader program is valid
		 */
		bool IsValid() const { return program != 0; }

	  private:
		GLuint program = 0;
	};

} // namespace cedar

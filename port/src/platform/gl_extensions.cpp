#include "platform/gl_extensions.h"

#include <SDL_video.h>

#include <iostream>
#include <type_traits>

namespace orphen::port::gl
{
  namespace
  {

    using FogCoordfProc = void(
#ifdef _WIN32
        __stdcall
#endif
        *)(float);

    // glFogCoordPointer(GLenum type, GLsizei stride, const void *pointer)
    using FogCoordPointerProc = void(
#ifdef _WIN32
        __stdcall
#endif
        *)(unsigned int, int, const void *);

    FogCoordfProc g_fogCoordf = nullptr;
    FogCoordPointerProc g_fogCoordPointer = nullptr;
    bool g_resolved = false;

    constexpr unsigned int kGlFloat = 0x1406; // GL_FLOAT

#ifdef _WIN32
#define ORPHEN_GL_CALL __stdcall
#else
#define ORPHEN_GL_CALL
#endif
    struct ShaderProcs
    {
      unsigned int(ORPHEN_GL_CALL *createShader)(unsigned int) = nullptr;
      void(ORPHEN_GL_CALL *shaderSource)(unsigned int, int, const char *const *, const int *) = nullptr;
      void(ORPHEN_GL_CALL *compileShader)(unsigned int) = nullptr;
      void(ORPHEN_GL_CALL *getShaderiv)(unsigned int, unsigned int, int *) = nullptr;
      void(ORPHEN_GL_CALL *getShaderInfoLog)(unsigned int, int, int *, char *) = nullptr;
      void(ORPHEN_GL_CALL *deleteShader)(unsigned int) = nullptr;
      unsigned int(ORPHEN_GL_CALL *createProgram)() = nullptr;
      void(ORPHEN_GL_CALL *attachShader)(unsigned int, unsigned int) = nullptr;
      void(ORPHEN_GL_CALL *linkProgram)(unsigned int) = nullptr;
      void(ORPHEN_GL_CALL *getProgramiv)(unsigned int, unsigned int, int *) = nullptr;
      void(ORPHEN_GL_CALL *useProgram)(unsigned int) = nullptr;
      int(ORPHEN_GL_CALL *getUniformLocation)(unsigned int, const char *) = nullptr;
      void(ORPHEN_GL_CALL *uniform1f)(int, float) = nullptr;
      void(ORPHEN_GL_CALL *uniform2f)(int, float, float) = nullptr;
      bool complete = true;
    };

    const ShaderProcs &shaderProcs()
    {
      static const ShaderProcs procs = [] {
        ShaderProcs loaded;
        const auto load = [&loaded](auto &slot, const char *name) {
          slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(SDL_GL_GetProcAddress(name));
          loaded.complete = loaded.complete && slot != nullptr;
        };
        load(loaded.createShader, "glCreateShader");
        load(loaded.shaderSource, "glShaderSource");
        load(loaded.compileShader, "glCompileShader");
        load(loaded.getShaderiv, "glGetShaderiv");
        load(loaded.getShaderInfoLog, "glGetShaderInfoLog");
        load(loaded.deleteShader, "glDeleteShader");
        load(loaded.createProgram, "glCreateProgram");
        load(loaded.attachShader, "glAttachShader");
        load(loaded.linkProgram, "glLinkProgram");
        load(loaded.getProgramiv, "glGetProgramiv");
        load(loaded.useProgram, "glUseProgram");
        load(loaded.getUniformLocation, "glGetUniformLocation");
        load(loaded.uniform1f, "glUniform1f");
        load(loaded.uniform2f, "glUniform2f");
        return loaded;
      }();
      return procs;
    }

  } // namespace

  bool loadFogCoordExtension()
  {
    if (g_resolved)
    {
      return g_fogCoordf != nullptr;
    }
    g_resolved = true;

    // The core 1.4 name first; EXT_fog_coord's is the same function under the
    // older name and some drivers export only that one.
    void *entry = SDL_GL_GetProcAddress("glFogCoordf");
    if (entry == nullptr)
    {
      entry = SDL_GL_GetProcAddress("glFogCoordfEXT");
    }

    g_fogCoordf = reinterpret_cast<FogCoordfProc>(entry);

    void *pointerEntry = SDL_GL_GetProcAddress("glFogCoordPointer");
    if (pointerEntry == nullptr)
    {
      pointerEntry = SDL_GL_GetProcAddress("glFogCoordPointerEXT");
    }
    g_fogCoordPointer = reinterpret_cast<FogCoordPointerProc>(pointerEntry);

    // Both or neither. The draw path is vertex arrays, so glFogCoordf alone
    // would let applyFogState select the 1/z curve and then have no way to
    // supply it -- leaving GL to fog every vertex by whatever the current fog
    // coordinate happened to be. A driver missing either one falls back to
    // GL's own eye-distance fog, which is wrong in the same way everywhere
    // instead of wrong unpredictably.
    if (g_fogCoordf == nullptr || g_fogCoordPointer == nullptr)
    {
      g_fogCoordf = nullptr;
      g_fogCoordPointer = nullptr;
      return false;
    }
    return true;
  }

  bool hasFogCoordPointer()
  {
    return g_fogCoordPointer != nullptr;
  }

  void fogCoordPointer(int stride, const void *pointer)
  {
    if (g_fogCoordPointer != nullptr)
    {
      g_fogCoordPointer(kGlFloat, stride, pointer);
    }
  }

  unsigned int buildProgram(const char *vertexSource, const char *fragmentSource)
  {
    constexpr unsigned int kFragmentShader = 0x8B30;
    constexpr unsigned int kVertexShader = 0x8B31;
    constexpr unsigned int kCompileStatus = 0x8B81;
    constexpr unsigned int kLinkStatus = 0x8B82;
    const ShaderProcs &gl = shaderProcs();
    if (!gl.complete)
    {
      std::cerr << "[gl] no shader support in this context\n";
      return 0;
    }
    const auto compile = [&gl](unsigned int kind, const char *source) -> unsigned int {
      const unsigned int shader = gl.createShader(kind);
      gl.shaderSource(shader, 1, &source, nullptr);
      gl.compileShader(shader);
      int compiled = 0;
      gl.getShaderiv(shader, kCompileStatus, &compiled);
      if (compiled == 0)
      {
        char log[1024] = "";
        gl.getShaderInfoLog(shader, sizeof(log), nullptr, log);
        std::cerr << "[gl] shader did not compile: " << log << '\n';
        gl.deleteShader(shader);
        return 0;
      }
      return shader;
    };
    const unsigned int vertex = compile(kVertexShader, vertexSource);
    const unsigned int fragment = compile(kFragmentShader, fragmentSource);
    if (vertex == 0 || fragment == 0)
    {
      return 0;
    }
    const unsigned int program = gl.createProgram();
    gl.attachShader(program, vertex);
    gl.attachShader(program, fragment);
    gl.linkProgram(program);
    int linked = 0;
    gl.getProgramiv(program, kLinkStatus, &linked);
    if (linked == 0)
    {
      std::cerr << "[gl] shader program did not link\n";
      return 0;
    }
    return program;
  }

  void useProgram(unsigned int program) { shaderProcs().useProgram(program); }

  void setUniform(unsigned int program, const char *name, float value)
  {
    shaderProcs().uniform1f(shaderProcs().getUniformLocation(program, name), value);
  }

  void setUniform(unsigned int program, const char *name, float x, float y)
  {
    shaderProcs().uniform2f(shaderProcs().getUniformLocation(program, name), x, y);
  }

  void fogCoord(float value)
  {
    if (g_fogCoordf != nullptr)
    {
      g_fogCoordf(value);
    }
  }

} // namespace orphen::port::gl

/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#ifndef __SGCT__FONTMANAGER__H__
#define __SGCT__FONTMANAGER__H__

#ifdef SGCT_HAS_TEXT

#include <sgct/sgctexports.h>

#include <sgct/font.h>
#include <sgct/glm.h>
#include <sgct/shaderprogram.h>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

// Forward declaration of the FreeType type, which has to match FreeType's definition
struct FT_LibraryRec_;
using FT_Library = FT_LibraryRec_*;

namespace sgct::text {

class Font;

/**
 * Singleton for font handling. A lot of the font handling is based on Nehes tutorials for
 * freetype [link](http://nehe.gamedev.net/tutorial/freetype_fonts_in_opengl/24001/")
 *
 * How to load a font (somewhere in the OpenGL init callback or in callbacks with shared
 * OpenGL context):
 *
 * ```cpp
 * // Add Verdana size 14 to the FontManager using the system font path
 * if (!sgct::text::FontManager::instance().addFont("Verdana", "verdana.ttf"))
 *    sgct::text::FontManager::instance().getFont("Verdana", 14);
 *
 * // Add Special font from local path
 * if (!sgct::text::FontManager::instance().addFont(
 *       "Special",
 *       "Special.ttf",
 *       sgct::text::FontManager::Local
 *  ))
 * {
 *   sgct::text::FontManager::instance().getFont("Special", 14);
 * }
 * ```
 *
 * Then in the draw or draw2d callback the font can be rendered:
 * ```cpp
 * sgct::text::print(
 *     sgct::text::FontManager::instance().getFont("Verdana", 14),
 *     sgct::text::TopLeft,
 *     50,
 *     50,
 *     "Hello World"
 * );
 * ```
 *
 * SGCT has an internal font that can be used as well:
 * ```cpp
 * sgct::text::print(
 *     sgct::text::FontManager::instance().getDefaultFont(14),
 *     sgct::text::TopLeft,
 *     50,
 *     50,
 *     "Hello World"
 * );
 * ```
 *
 * Non ASCII characters are supported as well:
 * ```cpp
 * sgct::text::print(
 *     sgct::text::FontManager::instance().getDefaultFont(14),
 *     sgct::text::TopLeft,
 *     50,
 *     50,
 *     L"Hallå Världen"
 * );
 * ```
 */
class SGCT_EXPORT FontManager {
public:
    static FontManager& instance();
    static void destroy();

    /**
     * Destructor cleans up all font objects, textures and shaders.
     */
    ~FontManager();

    FontManager(const FontManager&) = delete;
    FontManager(FontManager&&) = delete;
    FontManager& operator=(const FontManager&) = delete;
    FontManager& operator=(FontManager&&) = delete;

    /**
     * Adds a font file to the manager.
     *
     * \param name Specify a name for the font
     * \param file Path to the font file
     * \param isAbsolutePath If this value is `true`, the \p file specifies an absolute
     *        path
     */
    bool addFont(std::string name, std::string file, bool isAbsolutePath = false);

    /**
     * Get a font face that is loaded into memory.
     *
     * \param name Name of the font
     * \param height Height in  pixels for the font
     * \return Pointer to the font face, `nullptr` if not found
     */
    Font* font(std::string_view name, unsigned int height = 10);

    /**
     * Binds the font shader and also sets the four uniform values for the
     * modelviewprojectionmatrix, the inner color of the text, the stroke color, and the
     * texture index at which the font information is stored.
     */
    void bindShader(const glm::mat4& mvp, const glm::vec4& color, int texture) const;

private:
    /**
     * Constructor initiates the freetype library.
     */
    FontManager();

    /**
     * Creates font textures with a specific height if a path to the font exists.
     *
     * \param name Name of the font
     * \param height Height of the font in pixels
     * \return Pointer to the newly created font, nullptr if something went wrong
     */
    std::unique_ptr<Font> createFont(std::string_view name, int height);

    static FontManager* _instance;

    FT_Library _library;

    /// Holds all predefined font paths for generating font glyphs
    std::map<std::string, std::string, std::less<>> _fontPaths;

    /// Compares the keys of #_fontMap, also with a `std::string_view` as the name, so
    /// that looking up a font does not have to create a `std::string`
    struct FontKeyLess {
        using is_transparent = void;

        template <typename Lhs, typename Rhs>
        bool operator()(const Lhs& lhs, const Rhs& rhs) const {
            return std::pair<std::string_view, unsigned int>(lhs.first, lhs.second) <
                std::pair<std::string_view, unsigned int>(rhs.first, rhs.second);
        }
    };

    /// All generated fonts
    std::map<
        std::pair<std::string, unsigned int>, std::unique_ptr<Font>, FontKeyLess
    > _fontMap;

    ShaderProgram _shader;
    int _mvpLocation = -1;
    int _colorLocation = -1;
    int _textureLocation = -1;
};

} // namespace sgct::text

#endif // SGCT_HAS_TEXT
#endif // __SGCT__FONTMANAGER__H__

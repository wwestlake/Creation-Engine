#pragma once
#include <JuceHeader.h>
#include "GameUiDesktop.h"
#include "Render/Scene/Camera.h"

namespace ce::gameui
{
class PlaneRenderer final {
public:
    void draw(juce::OpenGLContext&,const Camera&,const std::vector<WorldPanel>&);
    void release();
    int size() const { return static_cast<int>(textures_.size()); }
private:
    struct Texture {
        juce::Image source;
        juce::OpenGLTexture texture;
    };
    std::map<String,Texture> textures_;
    std::unique_ptr<juce::OpenGLShaderProgram> shader_;
    unsigned vao_{}, vertexBuffer_{};
    bool failed_{};
};
}

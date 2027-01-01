#include "GameUiPlaneRenderer.h"

#include <set>

namespace ce::gameui
{
using namespace juce::gl;
void PlaneRenderer::draw(juce::OpenGLContext& context,const Camera& camera,const std::vector<WorldPanel>& panels)
{
    if (panels.empty()) { textures_.clear(); return; }
    if (!shader_ && !failed_) {
        auto shader=std::make_unique<juce::OpenGLShaderProgram>(context);
        const auto vertex=R"(#version 330 core
            layout(location=0) in vec3 position;
            layout(location=1) in vec2 uv;
            uniform mat4 view,projection;
            out vec2 texcoord;
            void main() { texcoord=uv; gl_Position=projection*view*vec4(position,1.0); })";
        const auto fragment=R"(#version 330 core
            uniform sampler2D surfaceImage;
            in vec2 texcoord;
            out vec4 pixel;
            void main() { pixel=texture(surfaceImage,texcoord); if (pixel.a<=0.002) discard; })";
        if (!shader->addVertexShader(vertex) || !shader->addFragmentShader(fragment) || !shader->link()) {
            failed_=true;
            return;
        }
        shader_=std::move(shader);
        glGenVertexArrays(1,&vao_);
        glGenBuffers(1,&vertexBuffer_);
        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER,vertexBuffer_);
        glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,5*sizeof(float),nullptr);
        glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,5*sizeof(float),reinterpret_cast<const void*>(3*sizeof(float)));
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glBindVertexArray(0);
    }
    if (!shader_) return;
    shader_->use();
    shader_->setUniformMat4("view",camera.ViewMatrix().mat,1,GL_FALSE);
    shader_->setUniformMat4("projection",camera.ProjectionMatrix().mat,1,GL_FALSE);
    shader_->setUniform("surfaceImage",0);
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    GLint previousCull=glIsEnabled(GL_CULL_FACE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER,vertexBuffer_);
    std::set<String> used;
    for (const auto& panel : panels) {
        if (!panel.image.isValid()) continue;
        used.insert(panel.id);
        auto& texture=textures_[panel.id];
        texture.screen=panel.screen;
        if (texture.source!=panel.image) {
            texture.texture.loadImage(panel.image);
            texture.source=panel.image;
        }
        const auto& plane=panel.plane;
        if (panel.screen) {   // already in clip space, over the finished frame
            const juce::Matrix3D<float> identity;
            shader_->setUniformMat4("view",identity.mat,1,GL_FALSE);
            shader_->setUniformMat4("projection",identity.mat,1,GL_FALSE);
            glDisable(GL_DEPTH_TEST);
        }
        const auto top=static_cast<float>(panel.image.getHeight())/texture.texture.getHeight();
        const auto right=static_cast<float>(panel.image.getWidth())/texture.texture.getWidth();
        std::array<float,20> points{};
        const std::array<Point,4> corners{{{0,0},{0,1},{1,0},{1,1}}};
        for (std::size_t i=0;i<corners.size();++i) {
            const auto p=corners[i];
            points[i*5]=static_cast<float>(plane.origin.x+plane.across.x*p.x+plane.down.x*p.y);
            points[i*5+1]=static_cast<float>(plane.origin.y+plane.across.y*p.x+plane.down.y*p.y);
            points[i*5+2]=static_cast<float>(plane.origin.z+plane.across.z*p.x+plane.down.z*p.y);
            points[i*5+3]=static_cast<float>(p.x)*right;
            points[i*5+4]=1.0f-static_cast<float>(p.y)*top;
        }
        texture.texture.bind();
        glBufferData(GL_ARRAY_BUFFER,sizeof(points),points.data(),GL_STREAM_DRAW);
        glDrawArrays(GL_TRIANGLE_STRIP,0,4);
        if (panel.screen) {
            shader_->setUniformMat4("view",camera.ViewMatrix().mat,1,GL_FALSE);
            shader_->setUniformMat4("projection",camera.ProjectionMatrix().mat,1,GL_FALSE);
            glEnable(GL_DEPTH_TEST);
        }
    }
    std::erase_if(textures_,[&](const auto& item){return !used.contains(item.first);});
    glBindTexture(GL_TEXTURE_2D,0);
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
    if (previousCull) glEnable(GL_CULL_FACE);
    glDisable(GL_BLEND);
}
void PlaneRenderer::release()
{
    textures_.clear();
    shader_.reset();
    if (vertexBuffer_) glDeleteBuffers(1,&vertexBuffer_);
    if (vao_) glDeleteVertexArrays(1,&vao_);
    vertexBuffer_=vao_=0;
    failed_=false;
}
}

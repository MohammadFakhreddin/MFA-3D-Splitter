#include "DisplayRenderPass.hpp"

#include "LogicalDevice.hpp"

namespace mfa
{

    //-------------------------------------------------------------------------------------------------

    DisplayRenderPass::DisplayRenderPass(
        std::shared_ptr<SwapChainRenderResource> swapChain,
        std::shared_ptr<DepthRenderResource> depth,
        std::shared_ptr<MSSAA_RenderResource> msaa
    )
        : RenderPass()
        , mSwapChain(std::move(swapChain))
        , mDepth(std::move(depth))
        , mMSAA(std::move(msaa))
    {
        CreateRenderPass();
        CreateFrameBuffers();
    }

    //-------------------------------------------------------------------------------------------------

    DisplayRenderPass::~DisplayRenderPass()
    {
        // This cleanup is optional. It is not important unless when order matters
        mFrameBuffers.clear();
        mRenderPass.reset();
    }

    //-------------------------------------------------------------------------------------------------

    VkRenderPass DisplayRenderPass::GetVkRenderPass()
    {
        return mRenderPass->vkRenderPass;
    }

    //-------------------------------------------------------------------------------------------------

    void DisplayRenderPass::Begin(RT::CommandRecordState & recordState, glm::vec4 backgroundColor)
    {
        RenderPass::Begin(recordState);

        auto surfaceCapabilities = LogicalDevice::GetSurfaceCapabilities();
        auto const swapChainExtend = VkExtent2D{
            .width = surfaceCapabilities.currentExtent.width,
            .height = surfaceCapabilities.currentExtent.height
        };

        RB::AssignViewportAndScissorToCommandBuffer(swapChainExtend, recordState.commandBuffer);

        std::vector<VkClearValue> clearValues(3);
        clearValues[0].color = VkClearColorValue{ .float32 = {backgroundColor.x, backgroundColor.y, backgroundColor.z, backgroundColor.w } };
        clearValues[1].color = VkClearColorValue{ .float32 = {backgroundColor.x, backgroundColor.y, backgroundColor.z, backgroundColor.w } };
        clearValues[2].depthStencil = { .depth = 1.0f, .stencil = 0 };

        RB::BeginRenderPass(
            recordState.commandBuffer,
            mRenderPass->vkRenderPass,
            GetFrameBuffer(recordState),
            swapChainExtend,
            static_cast<uint32_t>(clearValues.size()),
            clearValues.data()
        );
    }

    //-------------------------------------------------------------------------------------------------

    void DisplayRenderPass::End(RT::CommandRecordState & recordState)
    {
        RenderPass::End(recordState);

        if (LogicalDevice::IsWindowVisible() == false)
        {
            return;
        }

        RB::EndRenderPass(recordState.commandBuffer);

        auto const presentQueueFamily = LogicalDevice::GetPresentQueueFamily();
        auto const graphicQueueFamily = LogicalDevice::GetGraphicQueueFamily();

        // If present and graphics queue families differ, then another barrier is required
        if (presentQueueFamily != graphicQueueFamily)
        {
            // TODO Check that WTF is this ?
            VkImageSubresourceRange const subResourceRange{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            };

            VkImageMemoryBarrier const drawToPresentBarrier {
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                .srcQueueFamilyIndex = graphicQueueFamily,
                .dstQueueFamilyIndex = presentQueueFamily,
                .image = mSwapChain->GetSwapChainImage(recordState),
                .subresourceRange = subResourceRange
            };

            RB::PipelineBarrier(
                recordState.commandBuffer,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                1,
                &drawToPresentBarrier
            );
        }
    }

    //-------------------------------------------------------------------------------------------------

    VkFramebuffer DisplayRenderPass::GetFrameBuffer(RT::CommandRecordState const & recordState) const
    {
        return mFrameBuffers[recordState.imageIndex]->framebuffer;
    }

    //-------------------------------------------------------------------------------------------------

    VkFramebuffer DisplayRenderPass::GetFrameBuffer(uint32_t const imageIndex) const
    {
        return mFrameBuffers[imageIndex]->framebuffer;
    }

    //-------------------------------------------------------------------------------------------------

    void DisplayRenderPass::CreateFrameBuffers()
    {
        auto surfaceCapabilities = LogicalDevice::GetSurfaceCapabilities();
        auto const swapChainExtent = VkExtent2D{
            .width = surfaceCapabilities.currentExtent.width,
            .height = surfaceCapabilities.currentExtent.height
        };

        mFrameBuffers.clear();
        mFrameBuffers.resize(LogicalDevice::GetSwapChainImageCount());
        for (int i = 0; i < static_cast<int>(mFrameBuffers.size()); ++i)
        {
            std::vector<VkImageView> const attachments{
                mMSAA->GetImageGroup(i).imageView->imageView,
                mSwapChain->GetSwapChainImages().swapChainImageViews[i]->imageView,
                mDepth->GetDepthImage(i).imageView->imageView
            };
            mFrameBuffers[i] = std::make_shared<RT::FrameBuffer>(RB::CreateFrameBuffers(
                LogicalDevice::GetVkDevice(),
                mRenderPass->vkRenderPass,
                attachments.data(),
                static_cast<uint32_t>(attachments.size()),
                swapChainExtent,
                1
            ));
        }
    }

    //-------------------------------------------------------------------------------------------------

    void DisplayRenderPass::CreateRenderPass()
    {
        auto surfaceFormat = LogicalDevice::GetSurfaceFormat();
        auto depthFormat = LogicalDevice::GetDepthFormat();
        auto sampleCount = LogicalDevice::GetMaxSampleCount();

    	// Multi-sampled attachment that we render to
        VkAttachmentDescription const msaaAttachment{
            .format = surfaceFormat.format,
            .samples = sampleCount,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        };

        VkAttachmentDescription const swapChainAttachment{
            .format = surfaceFormat.format,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        };

        VkAttachmentDescription const depthAttachment{
            .format = depthFormat,
            .samples = sampleCount,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        };

        // Note: hardware will automatically transition attachment to the specified layout
        // Note: index refers to attachment descriptions array
        VkAttachmentReference msaaAttachmentReference{
            .attachment = 0,
            .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        };

        VkAttachmentReference swapChainAttachmentReference{
            .attachment = 1,
            .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        };

        VkAttachmentReference depthAttachmentRef{
            .attachment = 2,
            .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        };

        // Note: this is a description of how the attachments of the render pass will be used in this sub pass
        // e.g. if they will be read in shaders and/or drawn to
        std::vector<VkSubpassDescription> subPassDescription{
            VkSubpassDescription {
                .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
                .colorAttachmentCount = 1,
                .pColorAttachments = &msaaAttachmentReference,
                .pResolveAttachments = &swapChainAttachmentReference,
                .pDepthStencilAttachment = &depthAttachmentRef,
            }
        };

        std::vector<VkAttachmentDescription> attachments = { msaaAttachment, swapChainAttachment, depthAttachment };

        // The clears and layout transitions have to wait for the previous frame and for the acquired image.
        VkPipelineStageFlags const attachmentStages =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        VkSubpassDependency dependency{
            .srcSubpass = VK_SUBPASS_EXTERNAL,
            .dstSubpass = 0,
            .srcStageMask = attachmentStages,
            .dstStageMask = attachmentStages,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .dstAccessMask =
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        };

        mRenderPass = std::make_shared<RT::RenderPass>(RB::CreateRenderPass(
            LogicalDevice::GetVkDevice(),
            attachments.data(),
            static_cast<uint32_t>(attachments.size()),
            subPassDescription.data(),
            static_cast<uint32_t>(subPassDescription.size()),
            &dependency,
            1
        ));
    }

    //-------------------------------------------------------------------------------------------------

    void DisplayRenderPass::OnResize()
    {
        CreateFrameBuffers();
    }

    //-------------------------------------------------------------------------------------------------

}

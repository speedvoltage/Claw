#include "vulkan_setup.h"

#include <QDebug>
#include <QEventLoop>
#include <QGuiApplication>
#include <QSurfaceFormat>
#include <QTimer>
#include <QVulkanFunctions>
#include <QVulkanInstance>
#include <QWindow>
#include <rhi/qrhi_platform.h>

#include <algorithm>
#include <cstring>
#include <optional>
#include <vector>

namespace pble
{
    namespace
    {
        struct Qualification_t
        {
            QByteArray Uuid;
            QString strName;
            std::vector<uint32_t> PresentationQueues;
        };

        std::optional<Qualification_t> g_QualifiedDevice;

        class CProbeWindow final : public QWindow
        {
        public:
            QEventLoop m_Exposure;

        protected:
            void exposeEvent( QExposeEvent *pEvent ) override
            {
                QWindow::exposeEvent( pEvent );

                if ( isExposed() )
                    m_Exposure.quit();
            }
        };

        QByteArray DeviceUuid( QVulkanInstance &Instance, VkPhysicalDevice pPhysicalDevice )
        {
            VkPhysicalDeviceIDProperties ID{};
            ID.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;

            VkPhysicalDeviceProperties2 Properties{};
            Properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            Properties.pNext = &ID;

            Instance.functions()->vkGetPhysicalDeviceProperties2( pPhysicalDevice, &Properties );

            return QByteArray( reinterpret_cast<const char *>( ID.deviceUUID ), VK_UUID_SIZE );
        }

        bool SupportsSwapchain( QVulkanFunctions &Vk, VkPhysicalDevice pDevice )
        {
            uint32_t nCount = 0;

            if ( Vk.vkEnumerateDeviceExtensionProperties( pDevice, nullptr, &nCount, nullptr ) != VK_SUCCESS || !nCount )
                return false;

            std::vector<VkExtensionProperties> Extensions( nCount );

            if ( Vk.vkEnumerateDeviceExtensionProperties( pDevice, nullptr, &nCount, Extensions.data() ) != VK_SUCCESS )
                return false;

            Extensions.resize( nCount );

            return std::any_of( Extensions.begin(), Extensions.end(), []( const auto &Extension )
                                {
                                    return std::strcmp( Extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME ) == 0;
                                } );
        }

        std::vector<uint32_t> PresentationQueues( QVulkanInstance &Instance, VkPhysicalDevice pDevice,
                                                  QWindow &Window )
        {
            auto &Vk = *Instance.functions();
            uint32_t nCount = 0;
            Vk.vkGetPhysicalDeviceQueueFamilyProperties( pDevice, &nCount, nullptr );
            std::vector<VkQueueFamilyProperties> Families( nCount );
            Vk.vkGetPhysicalDeviceQueueFamilyProperties( pDevice, &nCount, Families.data() );

            std::vector<uint32_t> Queues;

            for ( uint32_t iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
            {
                if ( Families[iLoopIndex].queueCount && ( Families[iLoopIndex].queueFlags & VK_QUEUE_GRAPHICS_BIT ) &&
                     Instance.supportsPresent( pDevice, iLoopIndex, &Window ) )
                    Queues.push_back( iLoopIndex );
            }

            return Queues;
        }
    }

    bool PrepareViewportVulkan( QString &strError )
    {
        strError.clear();

        if ( g_QualifiedDevice )
            return true;

        QVulkanInstance Instance;
        Instance.setApiVersion( QVersionNumber( 1, 1 ) );

        if ( !Instance.create() )
        {
            strError = QStringLiteral( "Vulkan 1.1 initialization failed (VkResult %1)." ).arg( int( Instance.errorCode() ) );

            return false;
        }

        CProbeWindow Window;
        Window.setTitle( QStringLiteral( "P.B.L.E. graphics setup" ) );
        Window.setFlags( Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus );
        Window.setSurfaceType( QSurface::VulkanSurface );
        Window.setVulkanInstance( &Instance );
        Window.resize( 128, 80 );

        if ( QGuiApplication::platformName() == QLatin1String( "windows" ) )
        {
            Window.create();
        }
        else
        {
            Window.show();
            QTimer::singleShot( 1500, &Window.m_Exposure, &QEventLoop::quit );

            if ( !Window.isExposed() )
                Window.m_Exposure.exec( QEventLoop::ExcludeUserInputEvents );

            if ( !Window.isExposed() )
            {
                strError = QStringLiteral( "The Vulkan presentation probe did not receive an exposed window." );

                return false;
            }
        }

        auto pSurface = QVulkanInstance::surfaceForWindow( &Window );
        auto fnQueryCaps = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
            Instance.getInstanceProcAddr( "vkGetPhysicalDeviceSurfaceCapabilitiesKHR" ) );
        auto &Vk = *Instance.functions();
        uint32_t nCount = 0;

        if ( !pSurface || !fnQueryCaps || Vk.vkEnumeratePhysicalDevices( Instance.vkInstance(), &nCount, nullptr ) != VK_SUCCESS || !nCount )
        {
            strError = QStringLiteral( "Could not enumerate Vulkan devices for the presentation surface." );

            return false;
        }

        std::vector<VkPhysicalDevice> Devices( nCount );

        if ( Vk.vkEnumeratePhysicalDevices( Instance.vkInstance(), &nCount, Devices.data() ) != VK_SUCCESS )
        {
            strError = QStringLiteral( "Vulkan device enumeration failed." );

            return false;
        }

        QStringList Rejected;

        for ( uint32_t iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
        {
            const auto pDevice = Devices[iLoopIndex];
            VkPhysicalDeviceProperties Properties{};
            Vk.vkGetPhysicalDeviceProperties( pDevice, &Properties );
            const auto strName = QString::fromUtf8( Properties.deviceName );
            VkSurfaceCapabilitiesKHR Caps{};
            const auto ResultValue = fnQueryCaps( pDevice, pSurface, &Caps );
            const auto Extent = Caps.currentExtent;

            if ( Properties.apiVersion < VK_API_VERSION_1_1 || !SupportsSwapchain( Vk, pDevice ) ||
                 ResultValue != VK_SUCCESS || !Extent.width || !Extent.height ||
                 !( Caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT ) )
            {
                Rejected << QStringLiteral( "%1 (surface result %2, extent %3 x %4)" ).arg( strName ).arg( int( ResultValue ) ).arg( Extent.width ).arg( Extent.height );

                continue;
            }

            auto Queues = PresentationQueues( Instance, pDevice, Window );

            if ( Queues.empty() )
            {
                Rejected << QStringLiteral( "%1 (no graphics and presentation queue)" ).arg( strName );

                continue;
            }

            if ( !qputenv( "QT_VK_PHYSICAL_DEVICE_INDEX", QByteArray::number( iLoopIndex ) ) )
            {
                strError = QStringLiteral( "Could not select the qualified Vulkan adapter for Qt." );

                return false;
            }

            if ( QGuiApplication::platformName() == QLatin1String( "windows" ) )
            {
                auto Format = QSurfaceFormat::defaultFormat();

                if ( !Format.stereo() && Format.swapInterval() == 1 )
                {
                    Format.setSwapInterval( 0 );
                    QSurfaceFormat::setDefaultFormat( Format );
                }
            }

            g_QualifiedDevice = Qualification_t{ DeviceUuid( Instance, pDevice ), strName, std::move( Queues ) };
            qInfo().noquote() << "P.B.L.E. qualified Vulkan adapter" << strName << g_QualifiedDevice->Uuid.toHex();

            return true;
        }

        strError = QStringLiteral( "No Vulkan 1.1 graphics adapter can present to this window. %1" )
                       .arg( Rejected.join( QStringLiteral( ", " ) ) );

        return false;
    }

    bool VerifyViewportVulkan( QRhi *pDevice, QString &strError )
    {
        strError.clear();

        if ( !g_QualifiedDevice || !pDevice || pDevice->backend() != QRhi::Vulkan )
        {
            strError = QStringLiteral( "The viewport requires a qualified Vulkan device." );

            return false;
        }

        auto *pHandles = static_cast<const QRhiVulkanNativeHandles *>( pDevice->nativeHandles() );

        if ( !pHandles || !pHandles->inst || !pHandles->dev || !pHandles->physDev || !pHandles->gfxQueue ||
             pHandles->inst->apiVersion() < QVersionNumber( 1, 1 ) )
        {
            strError = QStringLiteral( "Qt did not supply the required Vulkan 1.1 device and queue." );

            return false;
        }

        const auto Uuid = DeviceUuid( *pHandles->inst, pHandles->physDev );
        const auto &Queues = g_QualifiedDevice->PresentationQueues;

        if ( Uuid != g_QualifiedDevice->Uuid ||
             std::find( Queues.begin(), Queues.end(), pHandles->gfxQueueFamilyIdx ) == Queues.end() )
        {
            strError = QStringLiteral( "Qt selected an unqualified Vulkan adapter or queue. Expected %1 (%2), received %3, queue %4." )
                           .arg( g_QualifiedDevice->strName, QString::fromLatin1( g_QualifiedDevice->Uuid.toHex() ),
                                 QString::fromLatin1( Uuid.toHex() ) )
                           .arg( pHandles->gfxQueueFamilyIdx );

            return false;
        }

        qInfo().noquote() << "P.B.L.E. viewport Vulkan adapter" << g_QualifiedDevice->strName << Uuid.toHex()
                          << "queue family" << pHandles->gfxQueueFamilyIdx;

        return true;
    }
}

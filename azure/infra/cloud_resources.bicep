metadata description = 'Cloud resources for the LoRa HAB ground station: IoT Hub, Azure SQL (Entra-only), and a Flex Consumption Python Function App.'

targetScope = 'resourceGroup'

type sqlEntraAdminType = {
  @description('Login name shown in SQL, e.g. the admin user principal name (you@nebraska.edu).')
  login: string

  @description('Microsoft Entra object ID of the admin user, group, or app.')
  objectId: string

  principalType: 'User' | 'Group' | 'Application'
}

type deviceIdsType = {
  @description('IoT Hub device ID for the ESP32 LoRa ground station (the only device with internet access).')
  groundStation: string

  @description('IoT Hub device ID for the Teensy 4.1 HAB flight computer. Its packets are forwarded by the ground station.')
  hab: string
}

@description('Azure region. The Azure for Students subscription restricts allowed regions (westus is allowed).')
param location string = resourceGroup().location

@description('Region for Azure SQL. Separate from `location` because some allowed regions (e.g. westus) restrict new SQL servers.')
param sqlLocation string = location

@description('Lowercase alphanumeric prefix for resource names. IoT Hub, SQL server, Function App, and storage names must be globally unique, so change this if a deployment reports a name conflict.')
@minLength(3)
@maxLength(10)
param projectName string = 'lorags'

@description('IoT Hub tier. Only one F1 (free) hub is allowed per subscription.')
@allowed([
  'F1'
  'S1'
])
param iotHubSku string = 'F1'

@description('Microsoft Entra principal that administers the Azure SQL server (SQL auth is disabled).')
param sqlAdmin sqlEntraAdminType

@description('Optional public IPv4 address allowed through the SQL firewall, e.g. the machine running the matplotlib web app.')
param clientIpAddress string = ''

param deviceIds deviceIdsType = {
  groundStation: 'ground-station-esp32'
  hab: 'hab-teensy41'
}

@description('Python version for the Function App.')
param pythonVersion string = '3.12'

param tags { *: string } = {
  project: 'LoRa-Ground-Station'
}

var iotHubName = '${projectName}-iot'
var iotConsumerGroupName = 'functions'
var sqlServerName = '${projectName}-sql'
var sqlDatabaseName = 'telemetry'
var functionAppName = '${projectName}-func'
var storageAccountName = '${projectName}st'
var deploymentContainerName = 'app-package'

var roleIds = {
  iotHubDataContributor: '4fc6c259-987e-4a07-842e-c321cc9d413f'
  monitoringMetricsPublisher: '3913510d-42f4-4e42-8a64-420c390055eb'
  storageBlobDataOwner: 'b7e6dc6d-f1e8-4753-8033-0f276bb0955b'
  storageQueueDataContributor: '974c5e8b-45b9-4653-ba55-5f855dd0fb88'
  storageTableDataContributor: '0a9a7e1f-b9d0-4cc4-a60d-0319b160aaa3'
}

resource logAnalytics 'Microsoft.OperationalInsights/workspaces@2023-09-01' = {
  name: '${projectName}-log'
  location: location
  tags: tags
  properties: {
    sku: {
      name: 'PerGB2018'
    }
    retentionInDays: 30
    // Caps ingestion so logging can't burn through student credit.
    workspaceCapping: {
      dailyQuotaGb: 1
    }
  }
}

resource appInsights 'Microsoft.Insights/components@2020-02-02' = {
  name: '${projectName}-appi'
  location: location
  tags: tags
  kind: 'web'
  properties: {
    Application_Type: 'web'
    WorkspaceResourceId: logAnalytics.id
    DisableLocalAuth: true
  }
}

resource iotHub 'Microsoft.Devices/IotHubs@2023-06-30' = {
  name: iotHubName
  location: location
  tags: tags
  sku: {
    name: iotHubSku
    capacity: 1
  }
  properties: {
    eventHubEndpoints: {
      events: {
        retentionTimeInDays: 1
        partitionCount: 2
      }
    }
    cloudToDevice: {
      maxDeliveryCount: 10
      defaultTtlAsIso8601: 'PT1H'
    }
  }
}

// IoT Hub's built-in endpoint isn't a declarable resource, so the parent can't be expressed with `parent`.
resource iotConsumerGroup 'Microsoft.Devices/IotHubs/eventHubEndpoints/ConsumerGroups@2023-06-30' = {
  #disable-next-line use-parent-property
  name: '${iotHub.name}/events/${iotConsumerGroupName}'
  properties: {
    name: iotConsumerGroupName
  }
}

// The built-in Event Hub-compatible endpoint only supports SAS auth, so the function reads it with the 'service' policy.
var iotServiceKey = filter(iotHub.listkeys().value, rule => rule.keyName == 'service')[0].primaryKey
var iotEventsConnectionString = 'Endpoint=${iotHub.properties.eventHubEndpoints.events.endpoint};SharedAccessKeyName=service;SharedAccessKey=${iotServiceKey};EntityPath=${iotHub.properties.eventHubEndpoints.events.path}'

resource sqlServer 'Microsoft.Sql/servers@2023-08-01' = {
  name: sqlServerName
  location: sqlLocation
  tags: tags
  properties: {
    minimalTlsVersion: '1.2'
    publicNetworkAccess: 'Enabled'
    administrators: {
      administratorType: 'ActiveDirectory'
      azureADOnlyAuthentication: true
      login: sqlAdmin.login
      sid: sqlAdmin.objectId
      principalType: sqlAdmin.principalType
      tenantId: tenant().tenantId
    }
  }

  // Flex Consumption apps have no fixed outbound IPs without a VNet, so allow Azure services.
  resource allowAzureServices 'firewallRules' = {
    name: 'AllowAllWindowsAzureIps'
    properties: {
      startIpAddress: '0.0.0.0'
      endIpAddress: '0.0.0.0'
    }
  }

  resource allowClientIp 'firewallRules' = if (!empty(clientIpAddress)) {
    name: 'AllowClientIp'
    properties: {
      startIpAddress: clientIpAddress
      endIpAddress: clientIpAddress
    }
  }

  // Azure SQL free offer: serverless GP with a monthly free allowance; pauses instead of billing when exhausted.
  resource database 'databases' = {
    name: sqlDatabaseName
    location: sqlLocation
    tags: tags
    sku: {
      name: 'GP_S_Gen5_2'
      tier: 'GeneralPurpose'
      family: 'Gen5'
      capacity: 2
    }
    properties: {
      useFreeLimit: true
      freeLimitExhaustionBehavior: 'AutoPause'
      autoPauseDelay: 60
      maxSizeBytes: 34359738368
      requestedBackupStorageRedundancy: 'Local'
      zoneRedundant: false
      collation: 'SQL_Latin1_General_CP1_CI_AS'
    }
  }
}

resource storage 'Microsoft.Storage/storageAccounts@2024-01-01' = {
  name: storageAccountName
  location: location
  tags: tags
  kind: 'StorageV2'
  sku: {
    name: 'Standard_LRS'
  }
  properties: {
    minimumTlsVersion: 'TLS1_2'
    supportsHttpsTrafficOnly: true
    allowBlobPublicAccess: false
    allowSharedKeyAccess: false
    defaultToOAuthAuthentication: true
  }

  resource blobService 'blobServices' = {
    name: 'default'

    resource deploymentContainer 'containers' = {
      name: deploymentContainerName
    }
  }
}

resource functionPlan 'Microsoft.Web/serverfarms@2024-11-01' = {
  name: '${projectName}-plan'
  location: location
  tags: tags
  kind: 'functionapp'
  sku: {
    name: 'FC1'
    tier: 'FlexConsumption'
  }
  properties: {
    reserved: true
  }
}

resource functionApp 'Microsoft.Web/sites@2024-11-01' = {
  name: functionAppName
  location: location
  tags: tags
  kind: 'functionapp,linux'
  identity: {
    type: 'SystemAssigned'
  }
  properties: {
    serverFarmId: functionPlan.id
    httpsOnly: true
    siteConfig: {
      minTlsVersion: '1.2'
      appSettings: [
        {
          name: 'AzureWebJobsStorage__accountName'
          value: storage.name
        }
        {
          name: 'AzureWebJobsStorage__credential'
          value: 'managedidentity'
        }
        {
          name: 'APPLICATIONINSIGHTS_CONNECTION_STRING'
          value: appInsights.properties.ConnectionString
        }
        {
          name: 'APPLICATIONINSIGHTS_AUTHENTICATION_STRING'
          value: 'Authorization=AAD'
        }
        {
          name: 'IOTHUB_EVENTS_CONNECTION'
          value: iotEventsConnectionString
        }
        {
          name: 'IOTHUB_EVENTHUB_NAME'
          value: iotHub.properties.eventHubEndpoints.events.path
        }
        {
          name: 'IOTHUB_CONSUMER_GROUP'
          value: iotConsumerGroupName
        }
        {
          name: 'IOTHUB_HOSTNAME'
          value: iotHub.properties.hostName
        }
        {
          name: 'GROUND_STATION_DEVICE_ID'
          value: deviceIds.groundStation
        }
        {
          name: 'HAB_DEVICE_ID'
          value: deviceIds.hab
        }
        {
          name: 'SqlConnectionString'
          value: 'Server=tcp:${sqlServer.properties.fullyQualifiedDomainName},1433;Initial Catalog=${sqlDatabaseName};Encrypt=True;TrustServerCertificate=False;Connection Timeout=60;Authentication=Active Directory Managed Identity;'
        }
      ]
    }
    functionAppConfig: {
      deployment: {
        storage: {
          type: 'blobContainer'
          value: '${storage.properties.primaryEndpoints.blob}${deploymentContainerName}'
          authentication: {
            type: 'SystemAssignedIdentity'
          }
        }
      }
      scaleAndConcurrency: {
        maximumInstanceCount: 40
        instanceMemoryMB: 2048
      }
      runtime: {
        name: 'python'
        version: pythonVersion
      }
    }
  }
  dependsOn: [
    iotConsumerGroup
  ]
}

var storageRoleIds = [
  roleIds.storageBlobDataOwner
  roleIds.storageQueueDataContributor
  roleIds.storageTableDataContributor
]

resource functionStorageRoles 'Microsoft.Authorization/roleAssignments@2022-04-01' = [
  for roleId in storageRoleIds: {
    name: guid(storage.id, functionApp.id, roleId)
    scope: storage
    properties: {
      roleDefinitionId: subscriptionResourceId('Microsoft.Authorization/roleDefinitions', roleId)
      principalId: functionApp.identity.principalId
      principalType: 'ServicePrincipal'
    }
  }
]

resource functionAppInsightsRole 'Microsoft.Authorization/roleAssignments@2022-04-01' = {
  name: guid(appInsights.id, functionApp.id, roleIds.monitoringMetricsPublisher)
  scope: appInsights
  properties: {
    roleDefinitionId: subscriptionResourceId('Microsoft.Authorization/roleDefinitions', roleIds.monitoringMetricsPublisher)
    principalId: functionApp.identity.principalId
    principalType: 'ServicePrincipal'
  }
}

// Lets the function invoke direct methods on the ground station (cloud -> ESP32 -> LoRa -> HAB commands).
resource functionIotHubRole 'Microsoft.Authorization/roleAssignments@2022-04-01' = {
  name: guid(iotHub.id, functionApp.id, roleIds.iotHubDataContributor)
  scope: iotHub
  properties: {
    roleDefinitionId: subscriptionResourceId('Microsoft.Authorization/roleDefinitions', roleIds.iotHubDataContributor)
    principalId: functionApp.identity.principalId
    principalType: 'ServicePrincipal'
  }
}

output iotHubName string = iotHub.name
output iotHubHostName string = iotHub.properties.hostName
output functionAppName string = functionApp.name
output functionAppHostName string = functionApp.properties.defaultHostName
output sqlServerName string = sqlServer.name
output sqlServerFqdn string = sqlServer.properties.fullyQualifiedDomainName
output sqlDatabaseName string = sqlServer::database.name
output deviceIds deviceIdsType = deviceIds
